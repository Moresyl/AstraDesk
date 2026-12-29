#include "seat/display.h"

#include "core/log.h"

#include <cmath>

namespace astra::display {

namespace {

constexpr int kScales[] = {100, 125, 150, 175, 200, 225, 250, 300, 350, 400, 450, 500};

struct DpiAwareOnce {
    DpiAwareOnce() { MakeThreadDpiAware(); }
};

}  // namespace

void MakeThreadDpiAware() {
    // DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2 == -4; may fail on old builds, ignore.
    // Awareness is per-thread, so the "done" flag must be thread_local.
    thread_local bool done = false;
    if (done) return;
    SetThreadDpiAwarenessContext(reinterpret_cast<DPI_AWARENESS_CONTEXT>(-4));
    done = true;
}

std::vector<int> AllowedScales() { return std::vector<int>(std::begin(kScales), std::end(kScales)); }

int NearestScale(int scale) {
    int best = 100;
    int bestDiff = 1 << 30;
    for (int s : kScales) {
        int diff = std::abs(s - scale);
        if (diff < bestDiff) {
            bestDiff = diff;
            best = s;
        }
    }
    return best;
}

int MmFromPx(int px, int scale) {
    if (scale <= 0) scale = 100;
    return static_cast<int>(std::llround(px * 2540.0 / (96.0 * scale)));
}

Info Measure() {
    // Per-monitor v2 awareness is set for the lifetime of this thread once requested;
    // use a thread_local guard so worker threads also measure physical pixels.
    thread_local DpiAwareOnce once;
    (void)once;

    Info info;
    info.width = GetSystemMetrics(SM_CXSCREEN);
    info.height = GetSystemMetrics(SM_CYSCREEN);
    if (info.width <= 0) info.width = 1280;
    if (info.height <= 0) info.height = 720;

    UINT dpi = 96;
    HMONITOR monitor = MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
    if (monitor) {
        // GetDpiForMonitor lives in shcore.dll, which may not be loaded on minimal images;
        // GetDpiForSystem and the device caps fallback keep this working everywhere.
        using GetDpiForMonitorFn = HRESULT(WINAPI*)(HMONITOR, int, UINT*, UINT*);
        static GetDpiForMonitorFn fn = [] {
            HMODULE shcore = LoadLibraryW(L"shcore.dll");
            if (!shcore) return static_cast<GetDpiForMonitorFn>(nullptr);
            return reinterpret_cast<GetDpiForMonitorFn>(
                reinterpret_cast<void*>(GetProcAddress(shcore, "GetDpiForMonitor")));
        }();
        UINT dx = 0, dy = 0;
        if (fn && SUCCEEDED(fn(monitor, 0 /* MDT_EFFECTIVE_DPI */, &dx, &dy)) && dx > 0) dpi = dx;
    }
    if (dpi == 96) {
        HDC dc = GetDC(nullptr);
        if (dc) {
            int px = GetDeviceCaps(dc, LOGPIXELSX);
            if (px > 0) dpi = static_cast<UINT>(px);
            ReleaseDC(nullptr, dc);
        }
    }
    if (dpi == 0) dpi = 96;
    info.dpi = static_cast<int>(dpi);
    info.scale = NearestScale(static_cast<int>(std::lround(dpi * 100.0 / 96.0)));
    return info;
}

Json ToJson(const Info& info) {
    Json j = Json::object();
    j["width"] = info.width;
    j["height"] = info.height;
    j["scale"] = info.scale;
    j["dpi"] = info.dpi;
    j["mmWidth"] = MmFromPx(info.width, info.scale);
    j["mmHeight"] = MmFromPx(info.height, info.scale);
    return j;
}

bool Apply(int width, int height, int scale, std::string* error) {
    auto fail = [&](const std::string& msg) {
        if (error) *error = msg;
        return false;
    };
    if (width < 640 || width > 8192) return fail("width out of range (640-8192)");
    if (height < 480 || height > 8192) return fail("height out of range (480-8192)");
    scale = std::clamp(scale, 100, 500);
    DISPLAY_DEVICEW device{};
    device.cb = sizeof(device);
    if (!EnumDisplayDevicesW(nullptr, 0, &device, 0)) return fail("no display device");
    DEVMODEW mode{};
    mode.dmSize = sizeof(mode);
    if (!EnumDisplaySettingsExW(device.DeviceName, ENUM_CURRENT_SETTINGS, &mode, 0)) {
        mode.dmSize = sizeof(mode);
        if (!EnumDisplaySettingsExW(device.DeviceName, ENUM_REGISTRY_SETTINGS, &mode, 0))
            return fail("could not read current display mode");
    }
    // ChangeDisplaySettingsExW works in physical pixels for a DPI-aware thread.
    mode.dmPelsWidth = static_cast<DWORD>(width);
    mode.dmPelsHeight = static_cast<DWORD>(height);
    mode.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT;
    LONG rc = ChangeDisplaySettingsExW(device.DeviceName, &mode, nullptr, CDS_UPDATEREGISTRY, nullptr);
    if (rc == DISP_CHANGE_SUCCESSFUL) return true;
    rc = ChangeDisplaySettingsExW(device.DeviceName, &mode, nullptr, 0, nullptr);
    if (rc == DISP_CHANGE_SUCCESSFUL) return true;
    return fail(std::format("ChangeDisplaySettingsExW returned {}", rc));
}

}  // namespace astra::display
