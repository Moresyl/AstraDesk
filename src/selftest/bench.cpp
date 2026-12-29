#include "selftest/bench.h"

#include "core/console.h"
#include "core/pipe.h"
#include "core/wts.h"
#include "seat/capture.h"
#include "seat/pixels.h"
#include "seat/readback.h"
#include <cstring>

#include <barrier>
#include <cmath>

namespace astra::bench {
namespace {
using Clock = std::chrono::steady_clock;

double Us(Clock::time_point start) {
    return std::chrono::duration<double, std::micro>(Clock::now() - start).count();
}

Json Summary(std::vector<double> values, double elapsedUs) {
    std::sort(values.begin(), values.end());
    const auto p = [&](int percent) { return values[(values.size() * percent + 99) / 100 - 1]; };
    return Json{{"samples", values.size()}, {"p50Us", p(50)}, {"p95Us", p(95)}, {"p99Us", p(99)},
                {"maxUs", values.back()}, {"perSecond", values.size() * 1e6 / std::max(elapsedUs, 1.0)}};
}

// A real named pipe in this process, never the user's daemon. Each call opens a
// fresh connection. The disconnect case deliberately closes two before writing.
Json PipeBench(int count, int clients, bool disconnect) {
    const auto name = L"\\\\.\\pipe\\astradesk-bench-" + Utf8ToWide(RandomHex(12));
    PipePeer local{GetCurrentProcessId(), wts::CurrentSessionId()};
    PipeServer server;
    std::string error;
    if (!server.Start(name, [local](const Json& req, PipePeer peer) {
            if (peer.pid != local.pid || peer.sessionId != local.sessionId) return MakeError("wrong client");
            return MakeOk(Json{{"value", req.intVal("value")}});
        }, &error)) return MakeError(error);
    const Json warm{{"op", "echo"}, {"value", 0}};
    for (int i = 0; i < 15; ++i) {
        auto r = PipeClient::Call(name, warm, 3000, local);
        if (!IsOk(r)) return r;
    }

    std::vector<double> times(count);
    std::atomic<int> bad{0};
    std::string firstError;
    auto record = [&](const Json& r) {
        if (bad.fetch_add(1) == 0) firstError = r.str("errorCode", "wrong_response");
    };
    Clock::time_point start;
    std::barrier begin(clients + 1, [&]() noexcept { start = Clock::now(); });
    std::vector<std::jthread> pool;
    for (int t = 0; t < clients; ++t) {
        pool.emplace_back([&, t] {
            begin.arrive_and_wait();
            for (int i = t; i < count; i += clients) {
                const Json req{{"op", "echo"}, {"value", i}};
                const auto stamp = Clock::now();
                if (disconnect) {
                    for (int j = 0; j < 2; ++j) {
                        const auto r = PipeClient::Call(name, req, 3000, {local.pid + 1, local.sessionId});
                        if (r.str("errorCode") != "wrong_peer") record(r);
                    }
                }
                auto r = PipeClient::Call(name, req, 3000, local);
                times[i] = Us(stamp);
                const auto* result = r.find("result");
                if (!IsOk(r) || !result || result->intVal("value", -1) != i) record(r);
            }
        });
    }
    begin.arrive_and_wait();
    pool.clear();
    const double elapsed = Us(start);
    server.Stop();
    auto out = Summary(std::move(times), elapsed);
    out["clients"] = clients;
    out["disconnectsPerRequest"] = disconnect ? 2 : 0;
    out["failures"] = bad.load();
    out["ok"] = bad.load() == 0;
    if (!firstError.empty()) out["firstError"] = firstError;
    return out;
}

// Separate wire overhead from image compression. A Base64-shaped response
// travels through the same serializer, named pipe and parser as a screenshot.
// Timing excludes payload generation and the byte-for-byte correctness check.
Json PayloadBench(int count, int kib) {
    static constexpr char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string data(static_cast<size_t>(kib) * 1024, ' ');
    for (size_t i = 0; i < data.size(); ++i) data[i] = alphabet[(i + i / 67) % 64];
    const Json payload{{"data", data}, {"mime", "image/jpeg"}, {"width", 1920}, {"height", 1080}};
    const auto name = L"\\\\.\\pipe\\astradesk-frame-" + Utf8ToWide(RandomHex(12));
    PipeServer server;
    PipePeer local{GetCurrentProcessId(), wts::CurrentSessionId()};
    std::string error;
    if (!server.Start(name, [&](const Json&, PipePeer peer) {
            if (peer.pid != local.pid || peer.sessionId != local.sessionId) return MakeError("wrong client");
            return MakeOk(payload);
        }, &error)) return MakeError(error);
    std::vector<double> encode, parse, trip;
    const Json req{{"op", "payload"}};
    for (int i = 0; i <= count; ++i) {
        auto at = Clock::now();
        auto text = payload.dump();
        const double enc = Us(at);
        at = Clock::now();
        auto parsed = Json::parse(text);
        const double dec = Us(at);
        if (!parsed || *parsed != payload) return MakeError("JSON payload corrupted");
        at = Clock::now();
        auto reply = PipeClient::Call(name, req, 30000, local);
        const double roundtrip = Us(at);
        const auto* res = reply.find("result");
        if (!IsOk(reply) || !res || *res != payload) return MakeError("pipe payload corrupted");
        if (!i) continue;  // warm-up
        encode.push_back(enc);
        parse.push_back(dec);
        trip.push_back(roundtrip);
    }
    server.Stop();
    auto stats = [](const std::vector<double>& samples) {
        double total = 0;
        for (const auto us : samples) total += us;
        return Summary(samples, total);
    };
    return Json{{"ok", true}, {"payloadKiB", kib}, {"dump", stats(encode)},
                {"parse", stats(parse)}, {"pipe", stats(trip)}};
}

// Recover an 8x8 grid (all four corners included) from one 1080p frame.
// Alternate a marker pixel before timing so a stale response cannot pass.
// Include parsing the local request and serializing + reading the reply.
Json PixelBench(int count, std::vector<uint8_t>& pixels, int width, int height) {
    const auto initial = pixels[0];
    ScopeExit restore([&] { pixels[0] = initial; });
    Json points = Json::array();
    for (int y = 0; y < 8; ++y)
        for (int x = 0; x < 8; ++x)
            points.push(Json{{"x", x * (width - 1) / 7}, {"y", y * (height - 1) / 7}});
    const auto request = Json{{"op", "pixels"}, {"points", points}}.dump();
    const auto sample = [&](capture::PixelBatch& batch, uint32_t) {
        capture::Result frame;
        frame.ok = batch.Sample(pixels, {0, 0, width, height});
        frame.screenWidth = width;
        frame.screenHeight = height;
        frame.method = "memory";
        return frame;
    };
    std::vector<double> values(count);
    std::string colors[2];
    size_t responseBytes = 0;
    double total = 0;
    for (int i = -2; i < count; ++i) {
        const auto parity = (i + 2) % 2;
        pixels[0] = parity ? 0 : 255;
        const auto start = Clock::now();
        const auto parsed = Json::parse(request);
        if (!parsed) return MakeError("pixel request could not be parsed");
        auto reply = capture::ReadPixels(*parsed, [] { return true; }, sample).dump();
        const auto decoded = Json::parse(reply);
        const auto* result = decoded ? decoded->find("result") : nullptr;
        const auto* items = result ? result->arrayAt("points") : nullptr;
        if (!items || items->size() != 64) return MakeError("invalid pixel reply");
        std::string actual;
        actual.reserve(64 * 7);
        for (const auto& point : items->asArray()) actual += point.str("rgb");
        const double us = Us(start);
        if (i < 0) {
            colors[parity] = actual;
        } else {
            if (actual != colors[parity] || colors[0] == colors[1]) return MakeError("stale pixel result");
            values[i] = us;
            total += us;
        }
        responseBytes = reply.size();
    }
    auto r = Summary(std::move(values), total);
    r["ok"] = true;
    r["requestBytes"] = request.size();
    r["responseBytes"] = responseBytes;
    r["colors"] = Json::array({colors[0], colors[1]});
    return r;
}

// Synthetic BGRA pattern. The image timings include image encoding and base64
// conversion only, with no capture of a real desktop, file writes or transport.
Json FrameBench(int count) {
    const auto co = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    ScopeExit done([&] { if (SUCCEEDED(co)) CoUninitialize(); });
    constexpr int w = 1920, h = 1080;
    std::vector<uint8_t> pixels(w * h * 4);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            auto p = &pixels[4 * (y * w + x)];
            const bool ink = x % 16 < 9 && y % 22 < 11 && (x + (y / 22) * 7) % 801 < 650;
            p[0] = ink ? 224 : static_cast<uint8_t>(x / 16 + 40);
            p[1] = ink ? 201 : static_cast<uint8_t>(y / 20 + 23);
            p[2] = ink ? 189 : 24;
            p[3] = 255;
        }
    }
    auto run = [&](std::string format, int maxWidth, bool crop, bool conditional) {
        capture::Options opts;
        opts.format = format;
        opts.quality = 80;
        opts.cursor = false;
        opts.maxWidth = maxWidth;
        if (crop) opts.region = capture::Region{200, 100, 640, 360};
        capture::FrameEncoder encoder;
        auto warm = encoder.Encode(pixels, w, h, opts);
        if (!warm.ok) return MakeError(warm.error);
        if (conditional) opts.ifFrame = warm.frameId;
        std::vector<double> values(count);
        size_t b64 = 0;
        const auto start = Clock::now();
        for (int i = 0; i < count; ++i) {
            auto time = Clock::now();
            auto r = encoder.Encode(pixels, w, h, opts);
            if (!r.ok || r.unchanged != conditional) return MakeError("unexpected frame response");
            auto payload = Base64Encode(r.bytes.data(), r.bytes.size());
            b64 = payload.size();
            values[i] = Us(time);
        }
        auto r = Summary(std::move(values), Us(start));
        r["ok"] = true;
        r["format"] = format;
        r["width"] = warm.width;
        r["height"] = warm.height;
        r["base64Bytes"] = b64;
        return r;
    };
    Json results = Json::object();
    results["png"] = run("png", 0, false, false);
    results["jpeg"] = run("jpeg", 0, false, false);
    results["jpeg960"] = run("jpeg", 960, false, false);
    results["region640"] = run("jpeg", 0, true, false);
    results["same"] = run("jpeg", 0, false, true);
    results["sameRegion"] = run("jpeg", 0, true, true);
    results["points64"] = PixelBench(count, pixels, w, h);
    bool ok = true;
    for (const auto& sample : results.asObject()) ok = ok && sample.second.boolVal("ok");
    results["ok"] = ok;
    return results;
}

}  // namespace

// Compare actual D3D11 staging and GDI blits on a generated image. The test
// never creates desktop duplication, obtains a screen DC, or reads user pixels.
Json Readback(int count, bool fixture) {
    using capture::Region;
    if (count < 1 || count > 500) return MakeError("Readback count out of range");
    const int width = fixture ? 173 : 1920;
    const int height = fixture ? 107 : 1080;
    HDC dc = CreateCompatibleDC(nullptr);
    if (!dc) return MakeError("No compatible memory DC");
    ScopeExit freeDc([&] { DeleteDC(dc); });
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = width;
    info.bmiHeader.biHeight = -height;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    auto bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!bitmap) return MakeError("No memory bitmap");
    ScopeExit freeBitmap([&] { DeleteObject(bitmap); });
    auto old = SelectObject(dc, bitmap);
    if (!old || old == HGDI_ERROR || !bits) return MakeError("Cannot select test bitmap");
    ScopeExit restore([&] { SelectObject(dc, old); });
    auto pixels = static_cast<uint8_t*>(bits);
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            auto* pixel = pixels + 4 * (y * width + x);
            pixel[0] = static_cast<uint8_t>(x);
            pixel[1] = static_cast<uint8_t>(y);
            pixel[2] = static_cast<uint8_t>((x * 13 + y) >> 4);
            pixel[3] = 0;
        }
    }

    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    auto create = [&](D3D_DRIVER_TYPE type) {
        return D3D11CreateDevice(nullptr, type, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0,
                                 D3D11_SDK_VERSION, device.put(), nullptr, context.put());
    };
    const bool hardware = !fixture && SUCCEEDED(create(D3D_DRIVER_TYPE_HARDWARE));
    if (!hardware && FAILED(create(D3D_DRIVER_TYPE_WARP))) return MakeError("No D3D11 device");
    D3D11_TEXTURE2D_DESC td{};
    td.Width = width;
    td.Height = height;
    td.ArraySize = td.MipLevels = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    D3D11_SUBRESOURCE_DATA data{pixels, static_cast<UINT>(4 * width), 0};
    ComPtr<ID3D11Texture2D> source;
    if (FAILED(device->CreateTexture2D(&td, &data, source.put()))) return MakeError("No test texture");

    capture::TextureReadback staging;
    std::vector<uint8_t> out;
    const auto check = [&](Region crop, const std::vector<uint8_t>& bytes) {
        if (bytes.size() != static_cast<size_t>(4 * crop.width * crop.height)) return false;
        for (int y = 0; y < crop.height; ++y) {
            for (int x = 0; x < crop.width; ++x) {
                const auto* expected = pixels + 4 * ((y + crop.y) * width + x + crop.x);
                const auto* actual = bytes.data() + 4 * (y * crop.width + x);
                if (std::memcmp(expected, actual, 3) || actual[3] != 255) return false;
            }
        }
        return true;
    };
    const auto run = [&](Region crop, bool d3d) {
        auto read = [&] {
            return d3d ? staging.Read(device.Get(), context.Get(), source.Get(), crop)
                       : capture::CopyGdiRegion(dc, crop, out, false);
        };
        if (!read()) return MakeError("Readback unavailable");
        std::vector<double> values(count);
        const auto start = Clock::now();
        for (auto& value : values) {
            const auto before = Clock::now();
            if (!read()) return MakeError("Readback failed");
            value = Us(before);
        }
        Json result = Summary(std::move(values), Us(start));
        const auto& bytes = d3d ? staging.Pixels() : out;
        result["ok"] = check(crop, bytes) && (!d3d || staging.Area() == crop);
        result["bytes"] = bytes.size();
        return result;
    };

    Json results{{"device", hardware ? "hardware" : "warp"}, {"width", width}, {"height", height}};
    for (bool d3d : {true, false}) {
        auto& measurements = results[d3d ? "d3d" : "gdi"];
        measurements["full"] = run({0, 0, width, height}, d3d);
        measurements["crop"] = run(fixture ? Region{19, 17, 93, 71} : Region{241, 65, 640, 360}, d3d);
        measurements["small"] = run({width - 64, height - 32, 64, 32}, d3d);
        measurements["shifted"] = run({2, 3, 64, 32}, d3d);
        for (const auto& [name, row] : measurements.asObject()) {
            if (!row.boolVal("ok")) return MakeError(std::string(d3d ? "D3D " : "GDI ") + name + " pixel check failed");
        }
    }
    if (staging.Read(device.Get(), context.Get(), source.Get(), {width - 1, height - 1, 2, 2}))
        return MakeError("Out-of-range readback accepted");
    staging.Clear();
    results["ok"] = staging.Pixels().empty();
    return results;
}

int Run(const std::vector<std::wstring>& args) {
    int count = 1000;
    int frames = 10;
    int payload = 0;
    int readback = 0;
    for (size_t i = 0; i < args.size(); ++i) {
        if (args[i] == L"--readback") {
            if (++i == args.size()) return 2;
            wchar_t* end = nullptr;
            const long n = std::wcstol(args[i].c_str(), &end, 10);
            if (args[i].empty() || *end || n < 1 || n > 500) return 2;
            readback = static_cast<int>(n);
        } else if (args[i] == L"--payload-kib") {
            if (++i == args.size()) return 2;
            wchar_t* end = nullptr;
            const long n = std::wcstol(args[i].c_str(), &end, 10);
            if (args[i].empty() || *end || n < 1 || n > 24576) return 2;
            payload = static_cast<int>(n);
        } else if (args[i] == L"--frames") {
            if (++i == args.size()) return 2;
            wchar_t* end = nullptr;
            const long n = std::wcstol(args[i].c_str(), &end, 10);
            if (args[i].empty() || *end || n < 0 || n > 1000) return 2;
            frames = static_cast<int>(n);
        } else if (args[i] == L"--iterations") {
            if (++i == args.size()) return 2;
            wchar_t* end = nullptr;
            const long n = std::wcstol(args[i].c_str(), &end, 10);
            if (*end || n < 10 || n > 100000) return 2;
            count = static_cast<int>(n);
        }
    }
    Json output = Json::object();
    output["version"] = kVersionA;
    output["pipe"] = PipeBench(count, 1, false);
    output["parallel"] = PipeBench(count, 8, false);
    output["disconnect"] = PipeBench(count, 1, true);
    if (frames) output["synthetic"] = FrameBench(frames);
    if (payload) output["payload"] = PayloadBench(frames ? frames : 10, payload);
    if (readback) output["readback"] = Readback(readback, false);
    const bool ok = (!readback || output["readback"].boolVal("ok")) && (!payload || output["payload"].boolVal("ok")) && output["pipe"].boolVal("ok") && output["parallel"].boolVal("ok") &&
                    output["disconnect"].boolVal("ok") && (!frames || output["synthetic"].boolVal("ok"));
    output["ok"] = ok;
    con::OutLine(output.dump(2));
    return ok ? 0 : 1;
}
}  // namespace astra::bench
