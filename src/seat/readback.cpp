#include "seat/readback.h"

#include <cstring>
#if defined(_M_X64)
#include <intrin.h>
#endif

namespace astra::capture {
namespace {

bool SaneSize(Region area) {
    return area.x >= 0 && area.y >= 0 && area.width > 0 && area.height > 0 &&
           area.width <= 16384 && area.height <= 16384 && uint64_t(area.width) * area.height <= 64u * 1024 * 1024;
}

}  // namespace

// Set the alpha channel while copying from the GPU mapping or GDI DIB.
void CopyOpaque(uint8_t* dst, const uint8_t* src, size_t bytes) {
    size_t i = 0;
#if defined(_M_X64)
    const auto alpha = _mm_set1_epi32(-16777216);  // 0xff000000
    for (; bytes - i >= 16; i += 16) {
        auto row = _mm_loadu_si128(reinterpret_cast<const __m128i*>(src + i));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + i), _mm_or_si128(row, alpha));
    }
#endif
    for (; i < bytes; i += 4) {
        std::memcpy(dst + i, src + i, 3);
        dst[i + 3] = 255;
    }
}

void TextureReadback::Clear() {
    staging_.Reset();
    area_ = {};
    if (!pixels_.empty()) SecureZeroMemory(pixels_.data(), pixels_.size());
    std::vector<uint8_t>().swap(pixels_);
}

bool TextureReadback::Read(ID3D11Device* device, ID3D11DeviceContext* context, ID3D11Texture2D* source, Region area) {
    if (!device || !context || !source || !SaneSize(area)) return false;
    D3D11_TEXTURE2D_DESC desc{};
    source->GetDesc(&desc);
    if (desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM || desc.SampleDesc.Count != 1 ||
        static_cast<uint64_t>(area.x) + area.width > desc.Width ||
        static_cast<uint64_t>(area.y) + area.height > desc.Height) return false;

    if (!staging_ || area.width != area_.width || area.height != area_.height) {
        Clear();
        D3D11_TEXTURE2D_DESC td{};
        td.Width = static_cast<UINT>(area.width);
        td.Height = static_cast<UINT>(area.height);
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_STAGING;
        td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (FAILED(device->CreateTexture2D(&td, nullptr, staging_.put()))) return false;
    }
    D3D11_BOX box{static_cast<UINT>(area.x), static_cast<UINT>(area.y), 0,
                  static_cast<UINT>(area.x + area.width), static_cast<UINT>(area.y + area.height), 1};
    context->CopySubresourceRegion(staging_.Get(), 0, 0, 0, 0, source, 0, &box);
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(context->Map(staging_.Get(), 0, D3D11_MAP_READ, 0, &mapped))) return false;
    ScopeExit unmap([&] { context->Unmap(staging_.Get(), 0); });
    const size_t rowBytes = static_cast<size_t>(area.width) * 4;
    if (!mapped.pData || mapped.RowPitch < rowBytes) return false;
    pixels_.resize(rowBytes * area.height);
    for (int y = 0; y < area.height; ++y) {
        CopyOpaque(pixels_.data() + static_cast<size_t>(y) * rowBytes,
                   static_cast<const uint8_t*>(mapped.pData) + static_cast<size_t>(y) * mapped.RowPitch, rowBytes);
    }
    area_ = area;
    return true;
}

bool CopyGdiRegion(HDC screen, Region area, std::vector<uint8_t>& out, bool includeLayered) {
    if (!screen || !SaneSize(area)) return false;
    const int width = area.width, height = area.height;
    HDC mem = CreateCompatibleDC(screen);
    if (!mem) return false;
    ScopeExit deleteMem([&] { DeleteDC(mem); });
    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = width;
    bmi.bmiHeader.biHeight = -height;  // top-down
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP dib = CreateDIBSection(mem, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!dib) return false;
    ScopeExit releaseDib([&] { DeleteObject(dib); });
    if (!bits) return false;
    HGDIOBJ old = SelectObject(mem, dib);
    if (!old || old == HGDI_ERROR) return false;
    ScopeExit restore([&] { SelectObject(mem, old); });
    BOOL ok = BitBlt(mem, 0, 0, width, height, screen, area.x, area.y, includeLayered ? SRCCOPY | CAPTUREBLT : SRCCOPY);
    GdiFlush();
    if (ok) {
        const size_t bytes = static_cast<size_t>(width) * height * 4;
        out.resize(bytes);
        CopyOpaque(out.data(), static_cast<const uint8_t*>(bits), bytes);
    }
    return ok != FALSE;
}

}  // namespace astra::capture
