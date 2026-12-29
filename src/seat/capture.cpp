#include "seat/capture.h"

#include "core/log.h"
#include "seat/display.h"
#include "seat/readback.h"
#include "seat/pixels.h"

#include <d3d11.h>
#include <dxgi1_2.h>
#include <shlwapi.h>
#include <wincodec.h>

#include <cstring>
#if defined(_M_X64)
#include <intrin.h>
#endif

namespace astra::capture {

namespace {

// ---------------------------------------------------------------- DXGI duplication

struct DxgiState {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<IDXGIOutputDuplication> duplication;
    TextureReadback frame;
    int width = 0;
    int height = 0;

    std::string rawFrameId;  // blank after acquisition, resource loss or cursor compositing

    void Reset() {
        rawFrameId.clear();
        frame.Clear();
        duplication.Reset();
        context.Reset();
        device.Reset();
        width = 0;
        height = 0;
    }
};

std::mutex g_mu;
DxgiState g_dxgi;
FrameEncoder g_encoder;
uint64_t g_retryDxgiAt = 0;
uint64_t g_lastCaptureMs = 0;
std::atomic<uint64_t> g_cacheGeneration{0};

bool ValidDimensions(int width, int height) {
    return width > 0 && height > 0 && width <= 16384 && height <= 16384 &&
           static_cast<uint64_t>(width) * height <= 64u * 1024 * 1024;
}

bool InitDxgi(DxgiState& s) {
    s.Reset();
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1,
                                        D3D_FEATURE_LEVEL_10_0};
    HRESULT hr = E_FAIL;
    for (D3D_DRIVER_TYPE type : {D3D_DRIVER_TYPE_HARDWARE, D3D_DRIVER_TYPE_WARP}) {
        hr = D3D11CreateDevice(nullptr, type, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels,
                               static_cast<UINT>(std::size(levels)), D3D11_SDK_VERSION, s.device.put(), nullptr,
                               s.context.put());
        if (SUCCEEDED(hr)) break;
    }
    if (FAILED(hr) || !s.device) return false;
    ComPtr<IDXGIDevice> dxgiDevice;
    if (FAILED(s.device.As(dxgiDevice))) return false;
    ComPtr<IDXGIAdapter> adapter;
    if (FAILED(dxgiDevice->GetAdapter(adapter.put()))) return false;
    ComPtr<IDXGIOutput> output;
    if (FAILED(adapter->EnumOutputs(0, output.put()))) return false;
    ComPtr<IDXGIOutput1> output1;
    if (FAILED(output.As(output1))) return false;
    hr = output1->DuplicateOutput(s.device.Get(), s.duplication.put());
    if (FAILED(hr) || !s.duplication) return false;
    DXGI_OUTPUT_DESC desc{};
    if (FAILED(output->GetDesc(&desc)) || !desc.AttachedToDesktop ||
        desc.DesktopCoordinates.left || desc.DesktopCoordinates.top ||
        (desc.Rotation != DXGI_MODE_ROTATION_IDENTITY && desc.Rotation != DXGI_MODE_ROTATION_UNSPECIFIED)) return false;
    s.width = desc.DesktopCoordinates.right - desc.DesktopCoordinates.left;
    s.height = desc.DesktopCoordinates.bottom - desc.DesktopCoordinates.top;
    return ValidDimensions(s.width, s.height);
}

// Only skip GPU readback on positive evidence. A move may bring pixels
// into the crop from anywhere else on the screen. Lost metadata, large
// updates or any uncertainty fall back to reading the current texture.
bool OutsideCache(IDXGIOutputDuplication* duplication, const DXGI_OUTDUPL_FRAME_INFO& info, Region cached) {
    if (!info.TotalMetadataBufferSize || info.TotalMetadataBufferSize > 4096) return false;
    const auto overlaps = [&](const RECT& r) {
        return r.left < cached.x + cached.width && r.right > cached.x &&
               r.top < cached.y + cached.height && r.bottom > cached.y;
    };
    UINT moveBytes = 0, dirtyBytes = 0;
    DXGI_OUTDUPL_MOVE_RECT moves[64];
    RECT dirty[128];
    if (FAILED(duplication->GetFrameMoveRects(sizeof(moves), moves, &moveBytes)) ||
        moveBytes > sizeof(moves) || moveBytes % sizeof(moves[0])) return false;
    for (size_t i = 0; i < moveBytes / sizeof(moves[0]); ++i)
        if (overlaps(moves[i].DestinationRect)) return false;
    if (FAILED(duplication->GetFrameDirtyRects(sizeof(dirty), dirty, &dirtyBytes)) ||
        dirtyBytes > sizeof(dirty) || dirtyBytes % sizeof(dirty[0])) return false;
    for (size_t i = 0; i < dirtyBytes / sizeof(dirty[0]); ++i)
        if (overlaps(dirty[i])) return false;
    return moveBytes + dirtyBytes == info.TotalMetadataBufferSize;
}

// Returns false when duplication is unavailable (device removed, access lost, no output).
bool GrabDxgi(DxgiState& s, Region area, const Region& screen, uint32_t eventWaitMs) {
    if (!s.duplication) {
        if (!InitDxgi(s)) return false;
    }
    for (int attempt = 0; attempt < 2; ++attempt) {
        DXGI_OUTDUPL_FRAME_INFO info{};
        ComPtr<IDXGIResource> resource;
        if (s.width != screen.width || s.height != screen.height) return false;
        const auto cached = s.frame.Area();
        const bool covered = cached.Contains(area);
        HRESULT hr = s.duplication->AcquireNextFrame(s.frame.Pixels().empty() ? 40 : eventWaitMs, &info, resource.put());
        if (hr == DXGI_ERROR_WAIT_TIMEOUT) {
            if (covered) return true;
            // A static desktop may not produce another frame after the caller
            // changes the crop. Recreate once to request an initial surface.
            if (attempt == 0 && !s.frame.Pixels().empty() && InitDxgi(s)) continue;
            return false;
        }
        if (hr == DXGI_ERROR_ACCESS_LOST || hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_INVALID_CALL) {
            s.Reset();
            if (attempt == 0) {
                if (!InitDxgi(s)) return false;
                continue;
            }
            return false;
        }
        if (FAILED(hr) || !resource) return false;
        ScopeExit releaseFrame([&] { s.duplication->ReleaseFrame(); });
        if (covered && (!info.LastPresentTime.QuadPart ||
                        (cached != screen && OutsideCache(s.duplication.Get(), info, cached)))) return true;
        s.rawFrameId.clear();
        ComPtr<ID3D11Texture2D> frame;
        if (FAILED(resource.As(frame)) || !frame) return false;
        D3D11_TEXTURE2D_DESC desc{};
        frame->GetDesc(&desc);
        if (desc.Width != static_cast<UINT>(s.width) || desc.Height != static_cast<UINT>(s.height) ||
            desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM) return false;
        return s.frame.Read(s.device.Get(), s.context.Get(), frame.Get(), area);
    }
    return false;
}

// ---------------------------------------------------------------- GDI fallback

bool GrabGdi(std::vector<uint8_t>& out, Region area) {
    HDC screen = GetDC(nullptr);
    if (!screen) return false;
    ScopeExit releaseScreen([&] { ReleaseDC(nullptr, screen); });
    return CopyGdiRegion(screen, area, out, true);
}

// g_mu protects the DXGI frame. Save only the affected rows while the
// cursor is overlaid, then restore them even if WIC or an allocation fails.
struct CursorPatch {
    std::vector<uint8_t> saved;
    uint8_t* origin = nullptr;
    size_t stride = 0, rowBytes = 0;

    void Save(uint8_t* start, size_t pitch, size_t bytes, int rows) {
        saved.resize(bytes * rows);
        origin = start;
        stride = pitch;
        rowBytes = bytes;
        for (int i = 0; i < rows; ++i)
            std::memcpy(saved.data() + i * rowBytes, origin + i * stride, rowBytes);
    }
    ~CursorPatch() {
        for (size_t i = 0; i < saved.size(); i += rowBytes)
            std::memcpy(origin + (i / rowBytes) * stride, saved.data() + i, rowBytes);
    }
};

void CompositeCursor(std::vector<uint8_t>& pixels, Region buffer, CursorPatch* undo) {
    const int width = buffer.width, height = buffer.height;
    CURSORINFO ci{};
    ci.cbSize = sizeof(ci);
    if (!GetCursorInfo(&ci) || (ci.flags & CURSOR_SHOWING) == 0 || !ci.hCursor) return;
    ICONINFO info{};
    if (!GetIconInfo(ci.hCursor, &info)) return;
    ScopeExit freeIcon([&] {
        if (info.hbmColor) DeleteObject(info.hbmColor);
        if (info.hbmMask) DeleteObject(info.hbmMask);
    });
    BITMAP image{};
    if (!GetObjectW(info.hbmColor ? info.hbmColor : info.hbmMask, sizeof(image), &image)) return;
    const int w = image.bmWidth, h = info.hbmColor ? image.bmHeight : image.bmHeight / 2;
    const int x = ci.ptScreenPos.x - static_cast<int>(info.xHotspot) - buffer.x;
    const int y = ci.ptScreenPos.y - static_cast<int>(info.yHotspot) - buffer.y;
    if (w <= 0 || h <= 0 || w > 1024 || h > 1024 || x >= width || y >= height || x <= -w || y <= -h) return;
    const int left = std::max(0, -x), right = std::min(w, width - x);
    const int top = std::max(0, -y), bottom = std::min(h, height - y);

    HDC dc = CreateCompatibleDC(nullptr);
    if (!dc) return;
    ScopeExit deleteDc([&] { DeleteDC(dc); });
    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = w;
    bmi.bmiHeader.biHeight = -h;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP dib = CreateDIBSection(dc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!dib) return;
    ScopeExit release([&] { DeleteObject(dib); });
    if (!bits) return;
    auto part = [&](int row) { return static_cast<uint8_t*>(bits) + (row * w + left) * 4; };
    auto screen = [&](int row) { return pixels.data() + ((row + y) * width + x + left) * 4; };
    const size_t bytes = (right - left) * 4;
    for (int row = top; row < bottom; ++row) std::memcpy(part(row), screen(row), bytes);
    HGDIOBJ old = SelectObject(dc, dib);
    if (!old || old == HGDI_ERROR) return;
    ScopeExit restore([&] { SelectObject(dc, old); });
    if (!DrawIconEx(dc, 0, 0, ci.hCursor, w, h, 0, nullptr, DI_NORMAL)) return;
    GdiFlush();
    if (undo) undo->Save(screen(top), width * 4, bytes, bottom - top);
    for (int row = top; row < bottom; ++row) {
        CopyOpaque(screen(row), part(row), bytes);
    }
}

// ---------------------------------------------------------------- WIC encoding

GUID ContainerFor(const std::string& format, bool& jpeg) {
    std::string f = Lower(format);
    jpeg = false;
    if (f == "jpg" || f == "jpeg") {
        jpeg = true;
        return GUID_ContainerFormatJpeg;
    }
    if (f == "bmp") return GUID_ContainerFormatBmp;
    return GUID_ContainerFormatPng;
}

// Both JPEG and BMP accept packed BGR. Feed WIC in small strips so the
// conversion never requires another full-screen bitmap. SSSE3 is optional.
void PackBgr(const uint8_t* bgra, uint8_t* bgr, size_t count) {
#if defined(_M_X64)
    static const bool canShuffle = [] {
        int features[4]{};
        __cpuid(features, 1);
        return (features[2] & (1 << 9)) != 0;
    }();
    if (canShuffle) {
        const auto order = _mm_setr_epi8(0, 1, 2, 4, 5, 6, 8, 9, 10, 12, 13, 14, -1, -1, -1, -1);
        while (count >= 16) {
            auto packed = [&](int p) {
                return _mm_shuffle_epi8(_mm_loadu_si128(reinterpret_cast<const __m128i*>(bgra + p)), order);
            };
            const auto a = packed(0), b = packed(16), c = packed(32), d = packed(48);
            _mm_storeu_si128(reinterpret_cast<__m128i*>(bgr), _mm_or_si128(a, _mm_slli_si128(b, 12)));
            _mm_storeu_si128(reinterpret_cast<__m128i*>(bgr + 16),
                             _mm_or_si128(_mm_srli_si128(b, 4), _mm_slli_si128(c, 8)));
            _mm_storeu_si128(reinterpret_cast<__m128i*>(bgr + 32),
                             _mm_or_si128(_mm_srli_si128(c, 8), _mm_slli_si128(d, 4)));
            bgra += 64;
            bgr += 48;
            count -= 16;
        }
    }
#endif
    for (size_t i = 0; i < count; ++i) std::memcpy(bgr + 3 * i, bgra + 4 * i, 3);
}

// Half-size screenshots are a common vision-model input. Compute the
// exact average of each 2x2 block, with a single rounding at the end.
void DownsampleHalf(const uint8_t* src, uint8_t* dst, int width, int height) {
    const size_t stride = static_cast<size_t>(width) * 4;
    for (int y = 0; y < height; y += 2) {
        const auto* top = src + y * stride;
        const auto* bottom = top + stride;
        int x = 0;
#if defined(_M_X64)
        for (; x + 4 <= width; x += 4) {
            const auto a = _mm_loadu_si128(reinterpret_cast<const __m128i*>(top + 4 * x));
            const auto b = _mm_loadu_si128(reinterpret_cast<const __m128i*>(bottom + 4 * x));
            const auto zero = _mm_setzero_si128();
            const auto lo = _mm_add_epi16(_mm_unpacklo_epi8(a, zero), _mm_unpacklo_epi8(b, zero));
            const auto hi = _mm_add_epi16(_mm_unpackhi_epi8(a, zero), _mm_unpackhi_epi8(b, zero));
            const auto sum = _mm_add_epi16(_mm_unpacklo_epi64(lo, hi), _mm_unpackhi_epi64(lo, hi));
            const auto avg = _mm_srli_epi16(_mm_add_epi16(sum, _mm_set1_epi16(2)), 2);
            _mm_storel_epi64(reinterpret_cast<__m128i*>(dst), _mm_packus_epi16(avg, zero));
            dst += 8;
        }
#endif
        for (; x < width; x += 2) {
            for (int c = 4 * x; c < 4 * x + 4; ++c)
                *dst++ = static_cast<uint8_t>((top[c] + top[c + 4] + bottom[c] + bottom[c + 4] + 2) / 4);
        }
    }
}

// Keep at most 32 output rows in scratch memory. For exact 2:1 scaling,
// consume two source rows per output row without a second full-frame buffer.
HRESULT WriteStrips(IWICBitmapFrameEncode* frame, const uint8_t* pixels, UINT width, UINT height,
                    bool half, bool bgr) {
    const UINT stripHeight = std::min(32u, height);
    const size_t count = static_cast<size_t>(width) * stripHeight;
    auto scaled = half ? std::make_unique_for_overwrite<uint8_t[]>(count * 4) : nullptr;
    auto packed = bgr ? std::make_unique_for_overwrite<uint8_t[]>(count * 3) : nullptr;
    const UINT stride = width * (bgr ? 3 : 4);
    for (UINT y = 0; y < height; y += stripHeight) {
        const UINT rows = std::min(stripHeight, height - y);
        const auto* src = pixels + static_cast<size_t>(y) * width * (half ? 16 : 4);
        if (half) {
            DownsampleHalf(src, scaled.get(), static_cast<int>(width * 2), static_cast<int>(rows * 2));
            src = scaled.get();
        }
        if (bgr) PackBgr(src, packed.get(), width * rows);
        const HRESULT hr = frame->WritePixels(rows, stride, rows * stride, bgr ? packed.get() : scaled.get());
        if (FAILED(hr)) return hr;
    }
    return S_OK;
}

bool EncodeWic(std::span<const uint8_t> pixels, int width, int height, const Options& options,
               std::vector<uint8_t>& out, int& outWidth, int& outHeight, std::string& error) {
    bool jpeg = false;
    GUID container = ContainerFor(options.format, jpeg);
    const bool bmp = Lower(options.format) == "bmp";
    ComPtr<IWICImagingFactory> factory;
    HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                  __uuidof(IWICImagingFactory), reinterpret_cast<void**>(factory.put()));
    if (FAILED(hr) || !factory) {
        error = "WIC imaging factory is not available";
        return false;
    }
    const bool half = width % 2 == 0 && height % 2 == 0 && options.maxWidth == width / 2;
    if (half) {
        width /= 2;
        height /= 2;
    }
    const bool resize = options.maxWidth > 0 && width > options.maxWidth;
    const bool rawPng = !jpeg && !bmp && !resize;
    UINT targetW = static_cast<UINT>(width);
    UINT targetH = static_cast<UINT>(height);
    ComPtr<IWICBitmap> bitmap;
    ComPtr<IWICBitmapSource> source;
    if (resize) {
        hr = factory->CreateBitmapFromMemory(targetW, targetH, GUID_WICPixelFormat32bppBGRA,
                                             targetW * 4, static_cast<UINT>(pixels.size()),
                                             const_cast<BYTE*>(pixels.data()), bitmap.put());
        if (FAILED(hr) || !bitmap) {
            error = "WIC CreateBitmapFromMemory failed";
            return false;
        }
        bitmap.As(source);
    }
    ComPtr<IWICBitmapScaler> scaler;
    if (resize) {
        targetW = static_cast<UINT>(options.maxWidth);
        targetH = static_cast<UINT>(std::max<long>(1, std::lround(height * (double)targetW / width)));
        if (SUCCEEDED(factory->CreateBitmapScaler(scaler.put())) &&
            SUCCEEDED(scaler->Initialize(bitmap.Get(), targetW, targetH, WICBitmapInterpolationModeFant))) {
            scaler.As(source);
        } else {
            error = "WIC resize failed";
            return false;
        }
    }
    const GUID pixelFormat = jpeg || bmp ? GUID_WICPixelFormat24bppBGR : GUID_WICPixelFormat32bppBGRA;
    ComPtr<IWICFormatConverter> converter;
    if (resize && (jpeg || bmp)) {
        if (FAILED(factory->CreateFormatConverter(converter.put())) ||
            FAILED(converter->Initialize(source.Get(), GUID_WICPixelFormat24bppBGR, WICBitmapDitherTypeNone, nullptr,
                                         0.0, WICBitmapPaletteTypeCustom))) {
            error = "WIC pixel format conversion failed";
            return false;
        }
        converter.As(source);
    }

    ComPtr<IStream> stream;
    stream.Attach(SHCreateMemStream(nullptr, 0));
    if (!stream) {
        error = "could not create the output stream";
        return false;
    }
    ComPtr<IWICBitmapEncoder> encoder;
    hr = factory->CreateEncoder(container, nullptr, encoder.put());
    if (SUCCEEDED(hr)) hr = encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache);
    ComPtr<IWICBitmapFrameEncode> frame;
    ComPtr<IPropertyBag2> properties;
    if (SUCCEEDED(hr)) hr = encoder->CreateNewFrame(frame.put(), properties.put());
    if (SUCCEEDED(hr) && jpeg && properties) {
        PROPBAG2 option{};
        option.pstrName = const_cast<LPOLESTR>(L"ImageQuality");
        VARIANT value;
        VariantInit(&value);
        value.vt = VT_R4;
        value.fltVal = static_cast<float>(std::clamp(options.quality, 1, 100)) / 100.0f;
        hr = properties->Write(1, &option, &value);
    }
    if (SUCCEEDED(hr) && rawPng && properties) {
        PROPBAG2 option{};
        option.pstrName = const_cast<LPOLESTR>(L"FilterOption");
        VARIANT value{};
        value.vt = VT_UI1;
        // Adjacent rows in a desktop tend to have long runs of identical colors.
        value.bVal = WICPngFilterUp;
        hr = properties->Write(1, &option, &value);
    }
    if (SUCCEEDED(hr)) hr = frame->Initialize(properties.Get());
    if (SUCCEEDED(hr)) hr = frame->SetSize(targetW, targetH);
    if (SUCCEEDED(hr)) {
        WICPixelFormatGUID pf = pixelFormat;
        hr = frame->SetPixelFormat(&pf);
        if (SUCCEEDED(hr) && !resize && !IsEqualGUID(pf, pixelFormat)) hr = WINCODEC_ERR_UNSUPPORTEDPIXELFORMAT;
    }
    if (SUCCEEDED(hr)) {
        // Data already has WIC's native BGRA layout. Skip allocating a second
        // full-size WIC bitmap and copying all rows back out of it.
        if (rawPng && !half) hr = frame->WritePixels(targetH, targetW * 4, static_cast<UINT>(pixels.size()),
                                                     const_cast<BYTE*>(pixels.data()));
        else if (!resize) hr = WriteStrips(frame.Get(), pixels.data(), targetW, targetH, half, jpeg || bmp);
        else hr = frame->WriteSource(source.Get(), nullptr);
    }
    if (SUCCEEDED(hr)) hr = frame->Commit();
    if (SUCCEEDED(hr)) hr = encoder->Commit();
    if (FAILED(hr)) {
        error = std::format("WIC encode failed: {}", WideToUtf8(HResultText(hr)));
        return false;
    }
    STATSTG stat{};
    if (FAILED(stream->Stat(&stat, STATFLAG_NONAME))) {
        error = "could not read the encoded image";
        return false;
    }
    const size_t size = static_cast<size_t>(stat.cbSize.QuadPart);
    out.resize(size);
    LARGE_INTEGER zero{};
    stream->Seek(zero, STREAM_SEEK_SET, nullptr);
    ULONG read = 0;
    if (FAILED(stream->Read(out.data(), static_cast<ULONG>(size), &read)) || read != size) {
        error = "could not read the encoded image";
        return false;
    }
    outWidth = static_cast<int>(targetW);
    outHeight = static_cast<int>(targetH);
    return true;
}

}  // namespace

void FrameEncoder::Clear() {
    if (!previous_.empty()) SecureZeroMemory(previous_.data(), previous_.size());
    std::vector<uint8_t>().swap(previous_);
    last_ = {};
}

Result FrameEncoder::Encode(std::span<const uint8_t> pixels, int width, int height, const Options& options) {
    return EncodeRegion(pixels, {0, 0, width, height}, width, height, options);
}

Result FrameEncoder::EncodeRegion(std::span<const uint8_t> pixels, Region buffer, int width, int height,
                                  const Options& options) {
    return EncodeImpl(pixels, width, height, options, buffer, false);
}

Result FrameEncoder::EncodeImpl(std::span<const uint8_t> pixels, int width, int height,
                                const Options& options, Region buffer, bool retainedPixels) {
    Result result;
    const auto region = options.region.value_or(Region{0, 0, width, height});
    const Region screen{0, 0, width, height};
    if (!ValidDimensions(width, height) || !screen.Contains(buffer) || !buffer.Contains(region) ||
        pixels.size() != static_cast<size_t>(buffer.width) * buffer.height * 4) {
        result.error = "invalid frame size or region outside the seat display";
        return result;
    }
    result.format = Lower(options.format);
    if (result.format == "jpg") result.format = "jpeg";
    if (result.format != "png" && result.format != "jpeg" && result.format != "bmp") {
        result.error = "expected png, jpeg or bmp";
        return result;
    }
    result.source = region;
    result.screenWidth = width;
    result.screenHeight = height;
    const size_t stride = static_cast<size_t>(region.width) * 4;
    const size_t size = stride * region.height;
    const auto row = [&](int y) {
        return pixels.data() + (static_cast<size_t>(region.y - buffer.y + y) * buffer.width + (region.x - buffer.x)) * 4;
    };
    result.baselineMatched = !options.ifFrame.empty() && last_.ok && options.ifFrame == last_.frameId &&
                last_.screenWidth == width && last_.screenHeight == height && last_.source == region &&
                options.quality == quality_ && options.maxWidth == maxWidth_ && options.cursor == cursor_ &&
                result.format == last_.format && previous_.size() == size;
    bool same = result.baselineMatched;
    const bool contiguous = region.width == buffer.width;
    if (same && !retainedPixels) {
        if (contiguous) same = std::memcmp(row(0), previous_.data(), size) == 0;
        else for (int y = 0; same && y < region.height; ++y)
            same = std::memcmp(row(y), previous_.data() + y * stride, stride) == 0;
    }
    if (same) {
        result = last_;
        result.baselineMatched = true;
        result.unchanged = true;
        return result;
    }
    // Keep exactly one comparison frame. Large displays are still capturable
    // but don't pin an unbounded cache after a request.
    constexpr size_t kCacheLimit = 64u << 20;
    if (previous_.size() != size) Clear();
    const bool keep = size <= kCacheLimit;
    std::vector<uint8_t> transient;
    auto& bitmap = keep ? previous_ : transient;
    last_ = {};
    if (contiguous) {
        bitmap.assign(row(0), row(0) + size);
    } else {
        bitmap.resize(size);
        for (int y = 0; y < region.height; ++y)
            std::memcpy(bitmap.data() + stride * y, row(y), stride);
    }
    result.ok = EncodeWic(bitmap, region.width, region.height, options, result.bytes,
                          result.width, result.height, result.error);
    if (keep && result.ok) {
        quality_ = options.quality;
        maxWidth_ = options.maxWidth;
        cursor_ = options.cursor;
        result.frameId = RandomHex(12);
        auto bytes = std::move(result.bytes);
        last_ = result;
        result.bytes = std::move(bytes);
    }
    return result;
}

void ReleaseCache(bool idleOnly) {
    std::unique_lock lock(g_mu, std::defer_lock);
    if (idleOnly) {
        if (!lock.try_lock() || !g_lastCaptureMs || NowMs() - g_lastCaptureMs < 30000) return;
    } else {
        lock.lock();
    }
    ++g_cacheGeneration;
    g_encoder.Clear();
    g_dxgi.Reset();
    g_lastCaptureMs = g_retryDxgiAt = 0;
}

namespace {

// Run either the encoder or a small read-only query while the retained
// duplication buffer is pinned. There is no intermediate image for queries.
template<class F>
Result WithFrame(const Options& options, uint32_t eventWaitMs, F&& consume) {
    display::MakeThreadDpiAware();
    std::lock_guard lock(g_mu);
    const auto now = NowMs();
    g_lastCaptureMs = now;
    std::vector<uint8_t> local;
    const Region screen{0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
    const auto area = options.region.value_or(screen);
    if (!ValidDimensions(screen.width, screen.height) || !screen.Contains(area)) {
        Result failure;
        failure.error = "invalid frame size or region outside the seat display";
        return failure;
    }
    bool dxgi = false;
    if (now >= g_retryDxgiAt || !options.allowGdi) {
        if (g_dxgi.duplication && (g_dxgi.width != screen.width || g_dxgi.height != screen.height)) g_dxgi.Reset();
        dxgi = GrabDxgi(g_dxgi, area, screen, std::min<uint32_t>(eventWaitMs, 50));
        if (!dxgi) {
            g_dxgi.Reset();
            g_retryDxgiAt = now + 3000;
        }
    }
    if (dxgi) {
        g_retryDxgiAt = 0;
    } else if (!options.allowGdi || !GrabGdi(local, area)) {
        Result failure;
        failure.error = "screen capture unavailable";
        g_encoder.Clear();
        return failure;
    }
    CursorPatch cursor;
    auto& pixels = dxgi ? g_dxgi.frame.Pixels() : local;
    const auto buffer = dxgi ? g_dxgi.frame.Area() : area;
    if (options.cursor) CompositeCursor(pixels, buffer, dxgi ? &cursor : nullptr);
    auto result = consume(pixels, buffer, screen, dxgi);
    result.method = dxgi ? "dxgi" : "gdi";
    return result;
}

}  // namespace

Result CaptureScreen(const Options& options, uint32_t eventWaitMs) {
    return WithFrame(options, eventWaitMs, [&](std::span<const uint8_t> pixels, Region buffer, Region screen, bool dxgi) {
        const bool retained = dxgi && !options.cursor && !options.ifFrame.empty() &&
                              g_dxgi.rawFrameId == options.ifFrame;
        auto result = g_encoder.EncodeImpl(pixels, screen.width, screen.height, options, buffer, retained);
        if (dxgi) g_dxgi.rawFrameId = options.cursor ? std::string() : result.frameId;
        return result;
    });
}

Result SampleScreen(PixelBatch& batch, uint32_t eventWaitMs) {
    return WithFrame(batch.CaptureOptions(), eventWaitMs,
                     [&](std::span<const uint8_t> pixels, Region buffer, Region screen, bool) {
        Result result;
        result.screenWidth = screen.width;
        result.screenHeight = screen.height;
        result.ok = batch.Sample(pixels, buffer);
        if (!result.ok) result.error = "invalid frame for pixel query";
        return result;
    });
}

Result ReadUntilChange(int waitMs, const std::function<Result(uint32_t)>& next,
                       const std::function<bool()>& active) {
    const auto generation = g_cacheGeneration.load();
    const auto available = [&] { return generation == g_cacheGeneration && active(); };
    const auto start = NowMs();
    const auto deadline = start + std::clamp(waitMs, 0, 10000);
    uint32_t eventWaitMs = 0;
    for (int samples = 1; available(); ++samples) {
        const auto before = NowMs();
        auto result = next(eventWaitMs);
        if (!available()) break;  // never send a late image after a desktop or lease transition
        const auto now = NowMs();
        result.samples = samples;
        result.elapsedMs = static_cast<int>(now - start);
        if (!result.ok || !result.unchanged || now >= deadline) return result;

        // On static DXGI frames the duplication event provides the wait. Avoid
        // spinning on unrelated updates outside the ROI. GDI gets a slower poll.
        const bool dxgi = result.method == "dxgi";
        const auto nextWake = (dxgi && samples == 1) ? now : std::min(deadline, before + (dxgi ? 20 : 80));
        if (nextWake > now) Sleep(static_cast<DWORD>(nextWake - now));
        const auto after = NowMs();
        eventWaitMs = dxgi && after < deadline ? static_cast<uint32_t>(std::min<uint64_t>(50, deadline - after)) : 0;
    }
    Result stopped;
    stopped.interrupted = true;
    return stopped;
}

bool SaveCapture(const std::wstring& path, const Options& options, std::string* error) {
    Options opts = options;
    opts.ifFrame.clear();
    // If no explicit format was requested, follow the file extension.
    if (opts.format.empty() || opts.format == "png") {
        std::wstring lower = Lower(path);
        if (lower.size() >= 5 && lower.rfind(L".jpeg") == lower.size() - 5) opts.format = "jpeg";
        else if (lower.size() >= 4 && lower.rfind(L".jpg") == lower.size() - 4) opts.format = "jpeg";
        else if (lower.size() >= 4 && lower.rfind(L".bmp") == lower.size() - 4) opts.format = "bmp";
    }
    Result r = CaptureScreen(opts);
    if (!r.ok) {
        if (error) *error = r.error;
        return false;
    }
    std::error_code ec;
    std::filesystem::path p(path);
    if (p.has_parent_path()) std::filesystem::create_directories(p.parent_path(), ec);
    if (!WriteFileBytes(path, r.bytes.data(), r.bytes.size())) {
        if (error) *error = "could not write the screenshot file";
        return false;
    }
    return true;
}

}  // namespace astra::capture
