#include "daemon/ui.h"

#include <wtsapi32.h>

#include "core/i18n.h"
#include "core/log.h"
#include "daemon/shell_icons.h"
#include "icon_ids.h"
#include "mcp/clients.h"

#include <cmath>

#include <dwmapi.h>
#include <shellapi.h>
#include <windowsx.h>

namespace astra::daemon {

namespace {

constexpr wchar_t kWindowClass[] = L"AstraDeskMainWindow";
constexpr UINT kMsgTray = WM_APP + 2;
constexpr UINT_PTR kTimerTick = 1;
constexpr UINT_PTR kTimerMotion = 2;
constexpr UINT kHotkeyStop = 1;
constexpr UINT kHotkeyFullscreen = 2;

constexpr float kDetailsW = 372.0f;

std::wstring W(const char* key) { return i18n::WTr(key); }
std::wstring W(const std::string& utf8) { return Utf8ToWide(utf8); }

D2D1_RECT_F Rect(float l, float t, float r, float b) { return D2D1::RectF(l, t, r, b); }

// SmartSizing maps the whole remote framebuffer onto its HWND. Fit the HWND
// itself in physical pixels so the picture and pointer share the same transform.
RECT FitDesktop(RECT area, int width, int height) {
    const LONG w = area.right - area.left, h = area.bottom - area.top;
    if (w <= 0 || h <= 0 || width <= 0 || height <= 0) return area;
    if (int64_t{w} * height <= int64_t{h} * width) {
        const LONG fit = std::clamp<LONG>(MulDiv(w, height, width), 1, h);
        area.top += (h - fit) / 2;
        area.bottom = area.top + fit;
    } else {
        const LONG fit = std::clamp<LONG>(MulDiv(h, width, height), 1, w);
        area.left += (w - fit) / 2;
        area.right = area.left + fit;
    }
    return area;
}

bool ViewerShownIn(const std::string& s) {
    return s == "connecting" || s == "signing-in" || s == "starting-host" || s == "ready";
}

bool IsStartingState(const std::string& s) {
    return s == "starting" || s == "connecting" || s == "signing-in" || s == "starting-host";
}

bool IsActiveState(const std::string& s) {
    return IsStartingState(s) || s == "ready" || s == "stopping" || s == "detached";
}

bool IsRestingState(const std::string& s) { return s == "stopped" || s == "error" || s == "logon-error"; }

}  // namespace

// ====================================================================== lifetime

Ui::Ui() { SetTheme(); }
Ui::~Ui() {
    Destroy();
}

bool Ui::Create(HINSTANCE instance, UiCallbacks callbacks, int initialShow, std::string* error, bool attachShell) {
    instance_ = instance;
    callbacks_ = std::move(callbacks);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = &Ui::WndProc;
    wc.hInstance = instance;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    const bool white = icons::DarkShell();
    wc.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(white ? IDI_ASTRADESK_WHITE : IDI_ASTRADESK_DARK));
    wc.hIconSm = wc.hIcon;
    wc.lpszClassName = kWindowClass;
    if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        if (error) *error = "RegisterClassEx failed: " + WinErrorUtf8(GetLastError());
        return false;
    }

    RECT work{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    dpi_ = GetDpiForSystem();
    if (!dpi_) dpi_ = 96;
    const int w = std::min<int>(work.right - work.left, MulDiv(1024, dpi_, 96));
    const int h = std::min<int>(work.bottom - work.top, MulDiv(640, dpi_, 96));
    const int x = work.left + std::max(0, static_cast<int>((work.right - work.left - w) / 2));
    const int y = work.top + std::max(0, static_cast<int>((work.bottom - work.top - h) / 2));
    HWND hwnd = CreateWindowExW(WS_EX_APPWINDOW, kWindowClass, L"AstraDesk",
                                WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, x, y, w, h, nullptr, nullptr, instance, this);
    if (!hwnd) {
        if (error) *error = "CreateWindowEx failed: " + WinErrorUtf8(GetLastError());
        return false;
    }
    hwnd_ = hwnd;
    threadId_ = GetCurrentThreadId();
    dpi_ = GetDpiForWindow(hwnd_);
    if (dpi_ == 0) dpi_ = 96;
    SetShellIcons(white);

    SetTheme();
    SetWindowPos(hwnd_, nullptr, 0, 0, 0, 0, SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);

    UpdateFrame();
    taskbarCreatedMsg_ = RegisterWindowMessageW(L"TaskbarCreated");
    WTSRegisterSessionNotification(hwnd_, NOTIFY_FOR_THIS_SESSION);
    SetTimer(hwnd_, kTimerTick, 250, nullptr);
    if (attachShell) AttachShell();

    alive_ = true;
    if (initialShow != SW_HIDE) {
        ShowWindow(hwnd_, initialShow);
        // A launcher's STARTUPINFO can override the first ShowWindow with SW_HIDE.
        if (!IsWindowVisible(hwnd_) || (initialShow == SW_SHOWMINNOACTIVE && !IsIconic(hwnd_)))
            ShowWindow(hwnd_, initialShow == SW_SHOWMINNOACTIVE ? initialShow : SW_SHOWNA);
        UpdateWindow(hwnd_);
    }
    return true;
}

void Ui::Destroy() {
    alive_ = false;
    DismissFlyout();
    if (hwnd_ && IsWindow(hwnd_)) {
        RemoveTrayIcon();
        KillTimer(hwnd_, kTimerMotion);
        KillTimer(hwnd_, kTimerTick);
        if (shellAttached_) {
            UnregisterHotKey(hwnd_, kHotkeyStop);
            UnregisterHotKey(hwnd_, kHotkeyFullscreen);
            shellAttached_ = false;
        }
        WTSUnRegisterSessionNotification(hwnd_);
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
    if (largeIcon_) DestroyIcon(std::exchange(largeIcon_, nullptr));
    if (smallIcon_) DestroyIcon(std::exchange(smallIcon_, nullptr));
    iconDpi_ = 0;
    DiscardDeviceResources();
    hits_.clear();
}

void Ui::RunMessageLoop() {
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
}

// ====================================================================== model & window state

void Ui::SetTheme() {
    DWORD light = 1, bytes = sizeof(DWORD);
    if (model_.theme == "system") {
        RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                     L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &light, &bytes);
    }
    dark_ = model_.theme == "dark" || (model_.theme == "system" && !light);
    p_ = dark_
        ? Palette{0x212121, 0x181818, 0x303030, 0x2C2C2C, 0x424242, 0x323232, 0xF5F5F5, 0xD4D4D4,
                  0xA7A7A7, 0x89B4F6, 0x56C697, 0xF4B860, 0xFF8989}
        : Palette{0xFFFFFF, 0xF9F9F9, 0xEAEAEA, 0xF1F1F1, 0xDEDEDE, 0xECECEC, 0x171717, 0x424242,
                  0x707077, 0x285EAE, 0x16865D, 0xA7650A, 0xBC3939};
    if (hwnd_) {
        const BOOL dark = dark_;
        DwmSetWindowAttribute(hwnd_, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));
        const COLORREF caption = dark_ ? RGB(33, 33, 33) : RGB(255, 255, 255);
        DwmSetWindowAttribute(hwnd_, DWMWA_CAPTION_COLOR, &caption, sizeof(caption));
    }
}

void Ui::UpdateFrame() {
    if (!hwnd_ || IsIconic(hwnd_)) return;
    // WM_NCCALCSIZE removes the entire non-client area. Explicitly opt back
    // into DWM's anti-aliased outline and shadow for a restored window.
    const bool rounded = !fullscreen_ && !IsZoomed(hwnd_);
    const auto mode = rounded ? DWMWCP_ROUND : DWMWCP_DONOTROUND;
    if (cornerMode_ != mode) {
        cornerMode_ = mode;
        nativeCorners_ = SUCCEEDED(DwmSetWindowAttribute(hwnd_, DWMWA_WINDOW_CORNER_PREFERENCE, &mode, sizeof(mode))) &&
                         !GetSystemMetrics(SM_REMOTESESSION);
    }
    UpdateRegion(rounded && !nativeCorners_);
}

void Ui::UpdateRegion(bool rounded) {
    // A region disables native rounding. Use it only for the fallback, and
    // relinquish ownership to USER32 only after SetWindowRgn succeeds.
    if (!rounded) {
        if (regionApplied_ && SetWindowRgn(hwnd_, nullptr, TRUE)) regionApplied_ = false;
        return;
    }
    RECT r{};
    if (!GetWindowRect(hwnd_, &r)) return;
    const auto w = r.right - r.left, h = r.bottom - r.top;
    if (w <= 0 || h <= 0 || (regionApplied_ && regionSize_.cx == w && regionSize_.cy == h)) return;
    const int diameter = MulDiv(16, dpi_, 96);
    auto region = CreateRoundRectRgn(0, 0, w + 1, h + 1, diameter, diameter);
    if (!region) return;
    if (SetWindowRgn(hwnd_, region, TRUE)) {
        regionApplied_ = true;
        regionSize_ = {w, h};
    } else DeleteObject(region);
}

void Ui::UpdateAnimation() {
    if (!hwnd_) return;
    const bool wanted = (model_.state == "starting" || model_.state == "stopping") &&
                        model_.preferences.animations && motionEnabled_ && !model_.locked &&
                        IsWindowVisible(hwnd_) && !IsIconic(hwnd_);
    if (wanted == animate_) return;
    if (wanted) {
        motionStart_ = NowMs();
        animate_ = SetTimer(hwnd_, kTimerMotion, 16, nullptr) != 0;
    } else {
        KillTimer(hwnd_, kTimerMotion);
        animate_ = false;
    }
}

void Ui::ResetInput() {
    focusIndex_ = SIZE_MAX;
    pressed_ = hover_ = B_None;
    hits_.clear();
}

void Ui::SetModel(const UiModel& model) {
    if (model == model_) return;
    if (model.state != model_.state || model.control != model_.control || model.locked != model_.locked ||
        model.doctorOk != model_.doctorOk || model.slot != model_.slot || model.doctorReady != model_.doctorReady ||
        model.english != model_.english || model.preferences.compactSidebar != model_.preferences.compactSidebar)
        ResetInput();
    if ((IsRestingState(model_.state) && !IsRestingState(model.state)) ||
        (model.state == "stopping" && model_.state != "stopping")) {
        mcpOpen_ = false;
        detailsOpen_ = false;
        detailsScroll_ = 0;
    }
    if (model.state != model_.state || model.sessionId != model_.sessionId || model.locked != model_.locked ||
        model.control != model_.control || model.hostPid != model_.hostPid)
        DismissFlyout();
    const bool updateChanged = model.updateState != model_.updateState || model.updateVersion != model_.updateVersion;
    const bool themeChanged = model.theme != model_.theme;
    const bool languageChanged = model.english != model_.english;
    const bool resized = model.width != model_.width || model.height != model_.height;
    if (model.state != model_.state && !ViewerShownIn(model.state)) SetFullscreen(false);
    model_ = model;
    if (themeChanged) SetTheme();
    if (themeChanged || languageChanged) RefreshSettings();
    else if (updateChanged) RefreshSettings(true);
    if (resized && callbacks_.onLayout) callbacks_.onLayout();
    UpdateAnimation();
    UpdateTrayTip();
    Refresh();
}

void Ui::SetStopProgress(uint64_t seconds, bool accepted) {
    if (model_.state != "stopping" || (model_.stopSeconds == seconds && model_.logoffAccepted == accepted)) return;
    model_.stopSeconds = seconds;
    model_.logoffAccepted = accepted;
    if (IsVisible()) Refresh();
}

void Ui::Refresh() {
    if (hwnd_ && IsWindow(hwnd_)) InvalidateRect(hwnd_, nullptr, FALSE);
}

void Ui::Show() {
    if (!alive_ || !hwnd_) return;
    AttachShell();
    if (IsIconic(hwnd_)) ShowWindow(hwnd_, SW_RESTORE);
    ShowWindow(hwnd_, IsZoomed(hwnd_) ? SW_SHOWMAXIMIZED : SW_SHOWNORMAL);
    // A launcher can supply SW_HIDE for the first ShowWindow call. An explicit
    // restore from the tray must still reveal the owner before opening a dialog.
    if (!IsWindowVisible(hwnd_)) ShowWindow(hwnd_, SW_SHOW);
    SetForegroundWindow(hwnd_);
    UpdateAnimation();
    Refresh();
    if (callbacks_.onLayout) callbacks_.onLayout();
}

void Ui::Hide() {
    if (!alive_ || !hwnd_) return;
    DismissFlyout();
    ShowWindow(hwnd_, SW_HIDE);
    UpdateAnimation();
    if (callbacks_.onLayout) callbacks_.onLayout();
}

// Minimized windows keep WS_VISIBLE for the shell, but cannot receive viewer
// input or present a confirmation until restored.
bool Ui::IsVisible() const { return alive_ && hwnd_ && IsWindowVisible(hwnd_) && !IsIconic(hwnd_); }

void Ui::SetFullscreen(bool on) {
    if (!alive_ || !hwnd_ || fullscreen_ == on || (on && !ViewerShownIn(model_.state))) return;
    DismissFlyout();
    fullscreen_ = on;
    if (on) {
        savedPlacement_.length = sizeof(savedPlacement_);
        GetWindowPlacement(hwnd_, &savedPlacement_);
        hasSavedPlacement_ = true;
        const LONG_PTR style = GetWindowLongPtrW(hwnd_, GWL_STYLE);
        SetWindowLongPtrW(hwnd_, GWL_STYLE, (style & ~static_cast<LONG_PTR>(WS_OVERLAPPEDWINDOW)) | WS_POPUP);
        MONITORINFO mi{};
        mi.cbSize = sizeof(mi);
        if (GetMonitorInfoW(MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST), &mi)) {
            SetWindowPos(hwnd_, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top, mi.rcMonitor.right - mi.rcMonitor.left,
                         mi.rcMonitor.bottom - mi.rcMonitor.top, SWP_FRAMECHANGED | SWP_SHOWWINDOW);
        }
    } else {
        const LONG_PTR style = GetWindowLongPtrW(hwnd_, GWL_STYLE);
        SetWindowLongPtrW(hwnd_, GWL_STYLE, (style & ~static_cast<LONG_PTR>(WS_POPUP)) | WS_OVERLAPPEDWINDOW);
        if (hasSavedPlacement_) SetWindowPlacement(hwnd_, &savedPlacement_);
        else ShowWindow(hwnd_, SW_SHOWNORMAL);
        SetWindowPos(hwnd_, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED);
    }
    UpdateFrame();
    Layout();
    Refresh();
}

void Ui::ToggleFullscreen() { SetFullscreen(!fullscreen_); }

void Ui::Toast(const std::string& text) {
    toastText_ = Utf8ToWide(text);
    toastUntil_ = NowMs() + 3800;
    Refresh();
}

void Ui::Balloon(const std::string& title, const std::string& text) {
    if (!trayAdded_ || !hwnd_) return;
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = hwnd_;
    nid.uID = 1;
    nid.uFlags = NIF_INFO;
    nid.hBalloonIcon = largeIcon_;
    nid.dwInfoFlags = NIIF_NOSOUND | (nid.hBalloonIcon ? NIIF_USER | NIIF_LARGE_ICON : NIIF_NONE);
    const std::wstring t = Utf8ToWide(title).substr(0, 63);
    const std::wstring m = Utf8ToWide(text).substr(0, 255);
    wcsncpy_s(nid.szInfoTitle, t.c_str(), _TRUNCATE);
    wcsncpy_s(nid.szInfo, m.c_str(), _TRUNCATE);
    Shell_NotifyIconW(NIM_MODIFY, &nid);
}

RECT Ui::ViewerRectPx() const {
    RECT rc{0, 0, 0, 0};
    if (!hwnd_ || !IsWindow(hwnd_)) return rc;
    GetClientRect(hwnd_, &rc);
    const float scale = DpiScale();
    const int toolbarPx = fullscreen_ ? 0 : static_cast<int>(std::lround(kToolbarH * scale));
    const int statusPx = fullscreen_ ? 0 : static_cast<int>(std::lround(kStatusH * scale));
    const int detailsPx = (detailsOpen_ && !fullscreen_) ? static_cast<int>(std::lround(kDetailsW * scale)) : 0;
    RECT r{};
    r.left = 0;
    r.top = toolbarPx;
    r.right = std::max(0L, rc.right - detailsPx);
    r.bottom = std::max<LONG>(r.top, rc.bottom - statusPx);
    return FitDesktop(r, model_.width, model_.height);
}

// ====================================================================== D2D resources

bool Ui::CreateDeviceResources() {
    if (!d2d_) {
        if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, d2d_.put()))) {
            log::Error("ui: D2D1CreateFactory failed");
            return false;
        }
    }
    if (!dwrite_) {
        if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                       reinterpret_cast<IUnknown**>(dwrite_.put())))) {
            log::Error("ui: DWriteCreateFactory failed");
            return false;
        }
    }
    CreateTextFormats();
    if (rt_) return true;
    if (!hwnd_) return false;
    RECT rc{};
    GetClientRect(hwnd_, &rc);
    D2D1_SIZE_U size = D2D1::SizeU(static_cast<UINT32>(std::max<LONG>(1, rc.right - rc.left)),
                                   static_cast<UINT32>(std::max<LONG>(1, rc.bottom - rc.top)));
    D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_DEFAULT, D2D1::PixelFormat(DXGI_FORMAT_UNKNOWN, D2D1_ALPHA_MODE_UNKNOWN),
        static_cast<float>(dpi_), static_cast<float>(dpi_));
    D2D1_HWND_RENDER_TARGET_PROPERTIES hprops = D2D1::HwndRenderTargetProperties(hwnd_, size);
    if (FAILED(d2d_->CreateHwndRenderTarget(props, hprops, windowTarget_.put())) || FAILED(windowTarget_.As(rt_))) {
        log::Error("ui: CreateHwndRenderTarget failed");
        return false;
    }
    return true;
}

void Ui::DiscardDeviceResources() {
    brush_.Reset();
    rt_.Reset();
    windowTarget_.Reset();
}

void Ui::SelectFonts() {
    // Match the Chinese runs explicitly, including punctuation, regardless of
    // the user's Windows display language. No machine-wide font registration.
    if (SUCCEEDED(dwrite_->GetSystemFontCollection(systemFonts_.put()))) {
        for (auto family : {L"Microsoft YaHei UI", L"Microsoft YaHei", L"Noto Sans SC", L"SimHei"}) {
            UINT32 index = 0;
            BOOL exists = FALSE;
            if (SUCCEEDED(systemFonts_->FindFamilyName(family, &index, &exists)) && exists) {
                cjk_ = family;
                break;
            }
        }
    }
}

void Ui::PrepareText() {
    rt_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    if (textParams_) rt_->SetTextRenderingParams(textParams_.Get());
}

void Ui::CreateTextFormats() {
    if (!dwrite_ || tfBody_) return;
    SelectFonts();
    // Use outline glyphs at small sizes. Per-pixel grid fitting otherwise
    // makes Chinese text jump in weight between 100% and fractional DPI.
    ComPtr<IDWriteFactory2> factory;
    if (SUCCEEDED(dwrite_.As(factory)))
        factory->CreateCustomRenderingParams(2.2f, 0.0f, 0.15f, 0, DWRITE_PIXEL_GEOMETRY_FLAT,
            DWRITE_RENDERING_MODE_NATURAL_SYMMETRIC, DWRITE_GRID_FIT_MODE_DISABLED, textParams_.put());
    auto make = [&](ComPtr<IDWriteTextFormat>& out, float size, DWRITE_FONT_WEIGHT weight, bool wrap = false) {
        if (FAILED(dwrite_->CreateTextFormat(L"Segoe UI", nullptr, weight,
                                             DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                             size, L"en-US", out.put()))) return;
        out->SetWordWrapping(wrap ? DWRITE_WORD_WRAPPING_WRAP : DWRITE_WORD_WRAPPING_NO_WRAP);
        out->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    };
    make(tfTitle_, 23, DWRITE_FONT_WEIGHT_SEMI_BOLD);
    make(tfBrand_, 13, DWRITE_FONT_WEIGHT_SEMI_BOLD);
    make(tfTagline_, 13, DWRITE_FONT_WEIGHT_NORMAL, true);
    make(tfBody_, 13, DWRITE_FONT_WEIGHT_NORMAL, true);
    make(tfWrap_, 13, DWRITE_FONT_WEIGHT_NORMAL, true);
    make(tfSmall_, 12, DWRITE_FONT_WEIGHT_NORMAL);
    make(tfButton_, 13, DWRITE_FONT_WEIGHT_NORMAL);
    make(tfState_, 20, DWRITE_FONT_WEIGHT_SEMI_BOLD);
    make(tfPanel_, 13, DWRITE_FONT_WEIGHT_SEMI_BOLD);
}

ComPtr<IDWriteTextLayout> Ui::TextLayout(const std::wstring& text, IDWriteTextFormat* tf, float w, float h) {
    ComPtr<IDWriteTextLayout> layout;
    if (!dwrite_ || !tf || text.empty() || w <= 0 || h <= 0 ||
        FAILED(dwrite_->CreateTextLayout(text.data(), static_cast<UINT32>(text.size()), tf, w, h, layout.put())))
        return {};
    for (UINT32 i = 0; i < text.size();) {
        if (text[i] < 0x2E80) { ++i; continue; }
        const UINT32 start = i;
        while (i < text.size() && text[i] >= 0x2E80) ++i;
        const DWRITE_TEXT_RANGE run{start, i - start};
        layout->SetFontCollection(systemFonts_.Get(), run);
        layout->SetFontFamilyName(cjk_, run);
        layout->SetLocaleName(L"zh-CN", run);
    }
    return layout;
}

ID2D1SolidColorBrush* Ui::Brush(uint32_t color, float alpha) {
    if (!brush_) rt_->CreateSolidColorBrush(D2D1::ColorF(color, alpha), brush_.put());
    else brush_->SetColor(D2D1::ColorF(color, alpha));
    return brush_.Get();
}

void Ui::FillRect(const D2D1_RECT_F& r, uint32_t rgb, float alpha) {
    if (auto brush = Brush(rgb, alpha)) rt_->FillRectangle(r, brush);
}

void Ui::FillRound(const D2D1_RECT_F& r, float radius, uint32_t rgb, float alpha) {
    if (auto brush = Brush(rgb, alpha)) rt_->FillRoundedRectangle(D2D1::RoundedRect(r, radius, radius), brush);
}

void Ui::StrokeRound(const D2D1_RECT_F& r, float radius, uint32_t rgb, float alpha, float width) {
    if (auto brush = Brush(rgb, alpha)) rt_->DrawRoundedRectangle(D2D1::RoundedRect(r, radius, radius), brush, width);
}

void Ui::DrawTextRect(const std::wstring& text, IDWriteTextFormat* tf, const D2D1_RECT_F& r, uint32_t rgb,
                      float alpha, DWRITE_TEXT_ALIGNMENT align, DWRITE_PARAGRAPH_ALIGNMENT valign) {
    auto layout = TextLayout(text, tf, r.right - r.left, r.bottom - r.top);
    if (!layout) return;
    layout->SetTextAlignment(align);
    layout->SetParagraphAlignment(valign);
    if (auto brush = Brush(rgb, alpha))
        rt_->DrawTextLayout(D2D1::Point2F(r.left, r.top), layout.Get(), brush, D2D1_DRAW_TEXT_OPTIONS_CLIP);
}

float Ui::MeasureHeight(const std::wstring& text, IDWriteTextFormat* tf, float width) {
    auto layout = TextLayout(text, tf, width, 100000);
    DWRITE_TEXT_METRICS m{};
    return layout && SUCCEEDED(layout->GetMetrics(&m)) ? std::ceil(m.height) + 2 : 0;
}

float Ui::MeasureWidth(const std::wstring& text, IDWriteTextFormat* tf) {
    auto layout = TextLayout(text, tf, 100000, 1000);
    DWRITE_TEXT_METRICS m{};
    return layout && SUCCEEDED(layout->GetMetrics(&m)) ? m.widthIncludingTrailingWhitespace : 0;
}

bool Ui::DrawButton(ButtonId id, const std::wstring& label, const D2D1_RECT_F& r, bool enabled, bool primary,
                    bool active, bool danger, Icon icon, bool ghost) {
    const bool down = enabled && pressed_ == id;
    const bool hot = enabled && hover_ == id;
    const auto color = !enabled ? p_.muted : primary ? p_.bg : danger ? p_.fail : p_.text;
    if (primary && enabled) {
        FillRound(r, (r.bottom - r.top) / 2, p_.text, down ? 0.72f : hot ? 0.86f : 1);
    } else if (active || hot || down) {
        FillRound(r, 8, active || down ? p_.selected : p_.hover);
    } else if (!ghost) {
        FillRound(r, 8, enabled ? p_.bg : p_.panel);
    }
    if (!ghost && !primary) StrokeRound(r, 8, p_.border);
    const float midX = (r.left + r.right) * 0.5f;
    const float midY = (r.top + r.bottom) * 0.5f;
    const float gap = icon == Icon::None || label.empty() ? 0.0f : 23.0f;
    if (icon != Icon::None) {
        const float x = label.empty() ? midX : midX - (MeasureWidth(label, tfButton_) + gap) / 2 + 8;
        Glyph(icon, x, midY, label.empty() ? 18.0f : 16.0f, color);
    }
    DrawTextRect(label, tfButton_, Rect(r.left + gap, r.top, r.right, r.bottom), color,
                 enabled ? 1.0f : 0.75f, DWRITE_TEXT_ALIGNMENT_CENTER);
    if (enabled) hits_.push_back({id, r});
    return true;
}

void Ui::DrawKeyValue(float x, float& y, float width, const std::wstring& label, const std::wstring& value) {
    const float split = x + 119;
    const float rowH = std::max(24.0f, MeasureHeight(value, tfWrap_, x + width - split) + 4);
    DrawTextRect(label, tfSmall_, Rect(x, y, split - 4, y + 24), p_.muted);
    DrawTextRect(value, tfWrap_, Rect(split, y, x + width, y + rowH), p_.secondary);
    y += rowH + 1;
}

// ====================================================================== layout & paint

void Ui::Layout() {
    if (!hwnd_ || !IsWindow(hwnd_)) return;
    ResetInput();
    if (windowTarget_) {
        RECT rc{};
        GetClientRect(hwnd_, &rc);
        windowTarget_->Resize(D2D1::SizeU(static_cast<UINT32>(std::max<LONG>(1, rc.right - rc.left)),
                                static_cast<UINT32>(std::max<LONG>(1, rc.bottom - rc.top))));
    }
    if (callbacks_.onLayout) callbacks_.onLayout();
}

bool Ui::RenderPreview(const UiModel& model, ID2D1RenderTarget* target, bool details, bool bottom, bool mcp) {
    if (hwnd_ || !target) return false;
    model_ = model;
    SetTheme();
    detailsOpen_ = details;
    if (mcp) Invoke(B_Mcp);
    target->AddRef();
    rt_.Attach(target);
    const auto size = rt_->GetSize();
    bool ok = Paint();
    if (ok && bottom) {
        detailsScroll_ = detailsMaxScroll_;
        ok = detailsScroll_ > 0 && Paint();
    }
    DiscardDeviceResources();
    if (!ok || hits_.empty()) return false;
    auto has = [&](ButtonId id) {
        return std::any_of(hits_.begin(), hits_.end(), [&](const Hit& h) { return h.id == id; });
    };
    if (!tfBrand_ || !tfButton_ || !has(B_Minimize) || !has(B_Maximize) || !has(B_CloseWindow)) return false;
    if (ViewerShownIn(model.state)) {
        for (auto id : {B_Stop, B_Settings})
            if (has(id) == model.locked) return false;
        if (model.state == "ready" && (!has(B_Fullscreen) || has(B_Display) == model.locked ||
                                       has(B_Control) == model.locked)) return false;
    } else if (has(B_Settings) == model.locked) return false;
    auto frame = [&](float x, float y, bool maximized = false) {
        return FrameHit({static_cast<LONG>(x), static_cast<LONG>(y)},
                        {static_cast<LONG>(size.width), static_cast<LONG>(size.height)}, maximized);
    };
    if (frame(size.width - 69, 23) != HTMAXBUTTON || frame(size.width - 23, 23) != HTCLIENT ||
        frame(size.width / 2, 1) != HTTOP || frame(1, size.height - 1) != HTBOTTOMLEFT ||
        frame(1, size.height - 1, true) != HTCLIENT) return false;
    for (const auto& hit : hits_) {
        if (hit.id != B_Maximize && hit.rect.top < kToolbarH &&
            frame((hit.rect.left + hit.rect.right) / 2, (hit.rect.top + hit.rect.bottom) / 2) != HTCLIENT) return false;
    }
    const bool home = IsRestingState(model.state);
    if (home && has(B_Display) == model.locked) return false;
    for (auto id : {B_Sidebar, B_Home, B_Mcp, B_Diagnostics})
        if (has(id) != (home && !model.locked)) return false;
    if (home && !model.locked && (HitTest(26, 20) != B_Sidebar || HitTest(26, 67) != B_Home ||
        HitTest(26, 104) != B_Mcp || HitTest(26, 141) != B_Diagnostics)) return false;
    if (mcp) {
        if (has(B_Start) || !has(B_ReadOnly) || !has(B_DesktopTools)) return false;
        for (int id = B_ClientFirst; id <= B_ClientLast; ++id)
            if (!has(static_cast<ButtonId>(id))) return false;
    }
    if (model.state == "stopped" && has(B_Start) && !details) {
        for (auto id : {B_GuideControl, B_GuideAgent, B_GuideDisplay, B_GuideBackground})
            if (!has(id)) return false;
    }
    if (!home || (!mcp && !details)) {
        const bool signin = model.state == "logon-error" && !model.SlotBlocked() && !model.locked && model.doctorOk;
        if (has(B_SignIn) != signin) return false;
        if (model.state == "stopped" && model.SlotBlocked() &&
            (has(B_Start) || has(B_Setup) || !has(B_CheckSlot))) return false;
        if (model.state == "stopped" && !model.SlotBlocked() && model.doctorOk &&
            has(B_Start) != model.doctorReady) return false;
        if (model.state == "detached" && (!has(B_Reconnect) || !has(B_Stop))) return false;
        if (model.state == "stopping" && (has(B_Stop) || has(B_Reconnect) || has(B_Start) ||
            has(B_StopInBackground) == model.locked)) return false;
    }
    if (home && details && (has(B_Start) || has(B_ClientFirst))) return false;
    if (details && !(has(B_OpenLog) && has(B_CopyLog) && has(B_Recheck))) return false;
    for (size_t i = 0; i < hits_.size(); ++i) {
        const auto& a = hits_[i].rect;
        if (a.left < 0 || a.top < 0 || a.right > size.width || a.bottom > size.height ||
            a.left >= a.right || a.top >= a.bottom) return false;
        for (size_t j = 0; j < i; ++j) {
            const auto& other = hits_[j].rect;
            if (a.left < other.right && a.right > other.left && a.top < other.bottom && a.bottom > other.top)
                return false;
        }
    }
    return true;
}

bool Ui::Paint() {
    if (!CreateDeviceResources() || !rt_) return false;
    if (hwnd_) {
        RECT client{};
        GetClientRect(hwnd_, &client);
        if (client.right <= client.left || client.bottom <= client.top) return false;
    }
    PrepareText();
    rt_->BeginDraw();
    rt_->SetTransform(D2D1::Matrix3x2F::Identity());
    rt_->Clear(D2D1::ColorF(p_.bg));
    hits_.clear();

    const D2D1_SIZE_F size = rt_->GetSize();
    const float width = size.width;
    const float height = size.height;
    const bool viewer = ViewerShownIn(model_.state);
    const float toolbarH = fullscreen_ ? 0.0f : kToolbarH;
    const float statusH = fullscreen_ || !viewer ? 0.0f : kStatusH;
    const bool home = IsRestingState(model_.state);
    const float sidebar = home ? (model_.preferences.compactSidebar ? 52.0f : 184.0f) : 0.0f;
    const float detailsW = (detailsOpen_ && !home && !fullscreen_) ? kDetailsW : 0.0f;

    const D2D1_RECT_F content = Rect(sidebar, toolbarH, width - detailsW, height - statusH);
    if (toolbarH > 0) PaintToolbar(width, viewer, sidebar);
    if (viewer) FillRect(content, 0x090909);
    else if (home && detailsOpen_) PaintDetails(content, true);
    else if (home && mcpOpen_) PaintMcp(content);
    else PaintDesktop(content);
    if (detailsW > 0) PaintDetails(Rect(width - detailsW, kToolbarH, width, height - statusH), false);
    if (home) PaintSidebar(sidebar, height);
    if (!fullscreen_) PaintCaption(width);
    if (statusH > 0) PaintStatusBar(width, height);

    if (focusIndex_ < hits_.size()) {
        const auto& r = hits_[focusIndex_].rect;
        StrokeRound(Rect(r.left - 3, r.top - 3, r.right + 3, r.bottom + 3), 10, p_.accent, 1, 1.5f);
    } else {
        focusIndex_ = SIZE_MAX;
    }

    if (!viewer && !toastText_.empty() && NowMs() < toastUntil_) {
        const float tw = std::min(width - 80.0f, MeasureWidth(toastText_, tfButton_) + 48.0f);
        const float th = std::clamp(MeasureHeight(toastText_, tfBody_, tw - 24) + 16, 38.0f, 112.0f);
        const D2D1_RECT_F tr = Rect((width - tw) / 2.0f, height - statusH - th - 18.0f, (width + tw) / 2.0f,
                                    height - statusH - 18.0f);
        FillRound(tr, 10.0f, p_.text, 0.98f);
        DrawTextRect(toastText_, tfBody_, Rect(tr.left + 12, tr.top, tr.right - 12, tr.bottom), p_.bg, 1.0f, DWRITE_TEXT_ALIGNMENT_CENTER,
                     DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    }

    const HRESULT hr = rt_->EndDraw();
    if (hr == D2DERR_RECREATE_TARGET) {
        DiscardDeviceResources();
        Refresh();
    }
    return SUCCEEDED(hr);
}

void Ui::PaintDetails(const D2D1_RECT_F& content, bool page) {
    if (!page) {
        FillRect(content, p_.panel);
        FillRect(Rect(content.left, content.top, content.left + 1, content.bottom), p_.border);
    }
    const float width = std::min(700.0f, content.right - content.left - (page ? 56 : 32));
    const float x = (content.left + content.right - width) * 0.5f;
    if (width < 80.0f) return;

    const float start = content.top + 50;
    const float bottom = content.bottom - 58;
    if (bottom <= start) return;
    DrawTextRect(W(page ? "nav.checks" : "panel.details"), page ? tfState_.Get() : tfPanel_.Get(),
                 Rect(x, content.top, x + width, start), p_.text);
    DrawButton(B_CloseDetails, {}, Rect(x + width - 32, content.top + 9, x + width, content.top + 41),
               true, false, false, false, Icon::Close, true);
    FillRect(Rect(x, start - 1, x + width, start), p_.border);
    auto drawSummary = [&](const D2D1_RECT_F& r) {
        const auto summary = model_.doctorFailures ? W(i18n::Fmt("doctor.issues", model_.doctorFailures)) :
            model_.doctorWarnings ? W(i18n::Fmt("doctor.warnings", model_.doctorWarnings)) : W("home.checked");
        const auto ink = model_.doctorFailures ? p_.fail : model_.doctorWarnings ? p_.warn : p_.ok;
        DrawTextRect(summary, tfSmall_, r, ink, 1, DWRITE_TEXT_ALIGNMENT_TRAILING);
    };
    if (page && model_.doctorReady) drawSummary(Rect(x + width * 0.5f, content.top, x + width - 46, start));
    rt_->PushAxisAlignedClip(Rect(content.left, start, content.right, bottom), D2D1_ANTIALIAS_MODE_ALIASED);
    float y = start + 10 - detailsScroll_;
    auto paragraph = [&](float indent, const std::wstring& text, uint32_t color, IDWriteTextFormat* tf) {
        if (text.empty()) return;
        const float h = MeasureHeight(text, tf, width - indent);
        DrawTextRect(text, tf, Rect(x + indent, y, x + width, y + h), color, 1,
                     DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
        y += h + 2;
    };
    if (!page && model_.doctorReady) {
        DrawTextRect(W("doctor.title"), tfButton_, Rect(x, y, x + width * 0.54f, y + 26), p_.text);
        drawSummary(Rect(x + width * 0.54f, y, x + width, y + 26));
        y += 34;
    }
    auto checks = [&](const char* level) {
        for (const UiCheck& c : model_.doctorChecks) {
            if (c.level != level) continue;
            FillRound(Rect(x, y + 6, x + 8, y + 14), 4, c.level == "fail" ? p_.fail : c.level == "warn" ? p_.warn : p_.ok);
            paragraph(16, W(c.name), p_.text, tfBody_);
            paragraph(16, W(c.detail), p_.secondary, tfWrap_);
            if (!c.fix.empty() && c.fix != c.detail) paragraph(16, W(c.fix), p_.accent, tfWrap_);
            y += 10;
        }
    };
    checks("fail");
    checks("warn");
    if (!model_.message.empty()) paragraph(0, W(model_.message), p_.secondary, tfWrap_);
    FillRect(Rect(x, y, x + width, y + 1), p_.border);
    y += 10;
    DrawKeyValue(x, y, width, W("f.state"), W(model_.stateLabel));
    DrawKeyValue(x, y, width, W("f.host"), W(model_.hostStatus));
    DrawKeyValue(x, y, width, W("f.seatDesktop"), W(("seatDesktop." + model_.seatDesktop).c_str()));
    DrawKeyValue(x, y, width, W("f.disconnects"), std::to_wstring(model_.disconnects));
    DrawKeyValue(x, y, width, W("f.session"), model_.sessionId ? std::to_wstring(model_.sessionId) : W("v.none"));
    DrawKeyValue(x, y, width, W("f.hostPid"), model_.hostPid ? std::to_wstring(model_.hostPid) : W("v.none"));
    DrawKeyValue(x, y, width, W("f.viewer"),
                 W(model_.viewerUnknown ? "v.unknown" : model_.connected ? "v.connected" : "v.disconnected"));
    DrawKeyValue(x, y, width, W("f.control"),
                 W(model_.locked ? "control.locked" : model_.control ? "control.on" : "control.view"));
    DrawKeyValue(x, y, width, W("f.display"), W(model_.displayText));
    DrawKeyValue(x, y, width, W("f.displayStartup"), W(model_.startupText));
    DrawKeyValue(x, y, width, W("f.lease"), W(model_.leaseText));
    DrawKeyValue(x, y, width, W("f.guard"), W(model_.guardText));
    DrawKeyValue(x, y, width, W("f.channel"), W(model_.channel));
    DrawKeyValue(x, y, width, W("f.daemonPid"), std::to_wstring(model_.daemonPid));
    DrawKeyValue(x, y, width, W("f.user"), W(model_.user));
    DrawKeyValue(x, y, width, W("f.elevated"), W(model_.elevated ? "v.yes" : "v.no"));
    DrawKeyValue(x, y, width, W("f.log"), W(model_.logPath));
    DrawKeyValue(x, y, width, W("f.stateDir"), W(model_.stateDir));

    y += 8;
    FillRect(Rect(x, y, x + width, y + 1), p_.border);
    y += 12;
    checks("pass");
    paragraph(0, W("panel.detailsHint"), p_.muted, tfWrap_);
    paragraph(0, W("home.hotkeys"), p_.muted, tfWrap_);
    if (!model_.elevated) paragraph(0, W("home.notElevated"), p_.warn, tfWrap_);
    rt_->PopAxisAlignedClip();
    detailsMaxScroll_ = std::max(0.0f, y + detailsScroll_ + 10 - bottom);
    if (detailsScroll_ > detailsMaxScroll_) {
        detailsScroll_ = detailsMaxScroll_;
        Refresh();
    }
    if (detailsMaxScroll_ > 0) {
        const float visible = bottom - start;
        const float thumb = std::max(24.0f, visible * visible / (visible + detailsMaxScroll_));
        const float pos = start + detailsScroll_ * (visible - thumb) / detailsMaxScroll_;
        FillRound(Rect(content.right - 8, pos, content.right - 4, pos + thumb), 2, p_.muted, 0.65f);
    }
    FillRect(Rect(x, bottom, x + width, bottom + 1), p_.border);
    const float by = bottom + 11;
    DrawButton(B_CopyLog, W("btn.copyLog"), Rect(x, by, x + 126, by + 35), true, false);
    DrawButton(B_OpenLog, W("btn.openLog"), Rect(x + 134, by, x + 229, by + 35), true, false);
    DrawButton(B_Recheck, W("btn.doctor"), Rect(x + width - 103, by, x + width, by + 35), true, false);
}

// ====================================================================== input

Ui::ButtonId Ui::HitTest(float xDip, float yDip) const {
    for (auto it = hits_.rbegin(); it != hits_.rend(); ++it) {
        const D2D1_RECT_F& r = it->rect;
        if (xDip >= r.left && xDip < r.right && yDip >= r.top && yDip < r.bottom) return it->id;
    }
    return B_None;
}

void Ui::RequestStop(bool quit) {
    if (model_.locked || model_.state == "stopping") return;
    if (!IsActiveState(model_.state) && !model_.sessionId && !model_.connected) {
        if (quit && callbacks_.onQuit) callbacks_.onQuit();
        return;
    }
    if (!IsVisible()) Show();
    OpenFlyout(quit ? FlyoutKind::Quit : FlyoutKind::Stop);
}

void Ui::Invoke(ButtonId id) {
    if (id >= B_ClientFirst && id <= B_ClientLast) {
        if (mcpOpen_ && !detailsOpen_ && !model_.locked && callbacks_.onCopyConfig)
            callbacks_.onCopyConfig(mcp::kClients[id - B_ClientFirst].id, readOnly_);
        return;
    }
    switch (id) {
        case B_Sidebar: {
            if (!IsRestingState(model_.state) || model_.locked || !callbacks_.onPreferences) break;
            auto next = model_.preferences;
            next.compactSidebar = !next.compactSidebar;
            if (!callbacks_.onPreferences(next)) Toast(i18n::Tr("prefs.error"));
            break;
        }
        case B_Home:
        case B_Mcp:
            if (!IsRestingState(model_.state)) break;
            mcpOpen_ = id == B_Mcp;
            if (detailsOpen_) ToggleDetails();
            ResetInput();
            Refresh();
            break;
        case B_Diagnostics:
            if (!detailsOpen_) ToggleDetails();
            break;
        case B_DesktopTools:
        case B_ReadOnly: readOnly_ = id == B_ReadOnly; Refresh(); break;
        case B_GuideControl:
        case B_GuideAgent:
        case B_GuideDisplay:
        case B_GuideBackground:
            guide_ = guide_ == id ? B_None : id;
            Refresh();
            break;
        case B_Start: if (callbacks_.onStart && !model_.SlotBlocked()) callbacks_.onStart(); break;
        case B_Stop: RequestStop(false); break;
        case B_StopInBackground: if (model_.state == "stopping") Hide(); break;
        case B_Minimize: PostMessageW(hwnd_, WM_SYSCOMMAND, SC_MINIMIZE, 0); break;
        case B_Maximize: PostMessageW(hwnd_, WM_SYSCOMMAND, IsZoomed(hwnd_) ? SC_RESTORE : SC_MAXIMIZE, 0); break;
        case B_CloseWindow: PostMessageW(hwnd_, WM_CLOSE, 0, 0); break;
        case B_Settings: OpenFlyout(FlyoutKind::Settings, id); break;
        case B_Control:
            if (model_.state == "ready" && !model_.locked && callbacks_.onToggleControl) callbacks_.onToggleControl();
            break;
        case B_Fullscreen:
            ToggleFullscreen();
            if (callbacks_.onLayout) callbacks_.onLayout();
            break;
        case B_Reconnect: if (callbacks_.onReconnect) callbacks_.onReconnect(); break;
        case B_SignIn: if (callbacks_.onSignIn) callbacks_.onSignIn(); break;
        case B_CloseDetails: ToggleDetails(); break;
        case B_Setup: if (callbacks_.onSetup) callbacks_.onSetup(); break;
        case B_CheckSlot:
        case B_Recheck: if (callbacks_.onRecheck) callbacks_.onRecheck(); break;
        case B_CopyLog: if (callbacks_.onCopyLog) callbacks_.onCopyLog(); break;
        case B_OpenLog: if (callbacks_.onOpenLog) callbacks_.onOpenLog(); break;
        case B_Display: OpenFlyout(FlyoutKind::Display, id); break;
        default: break;
    }
}

void Ui::ScrollDetails(float delta) {
    detailsScroll_ = std::clamp(detailsScroll_ + delta, 0.0f, detailsMaxScroll_);
    Refresh();
}

void Ui::ToggleDetails() {
    detailsScroll_ = 0;
    focusIndex_ = SIZE_MAX;
    detailsOpen_ = !detailsOpen_;
    Layout();
    Refresh();
}

void Ui::OnMouseMove(float xDip, float yDip) {
    const ButtonId id = HitTest(xDip, yDip);
    if (id != hover_) {
        hover_ = id;
        Refresh();
    }
    if (hwnd_) {
        const bool button = id != B_None && id != B_Minimize && id != B_Maximize && id != B_CloseWindow;
        SetCursor(LoadCursorW(nullptr, button ? IDC_HAND : IDC_ARROW));
    }
}

void Ui::OnMouseDown(float xDip, float yDip) {
    focusIndex_ = SIZE_MAX;
    if (hwnd_ && !model_.control) SetFocus(hwnd_);
    const ButtonId id = HitTest(xDip, yDip);
    if (id != B_None) {
        pressed_ = id;
        if (hwnd_) SetCapture(hwnd_);
        Refresh();
    }
}

void Ui::OnMouseUp(float xDip, float yDip) {
    if (pressed_ == B_None) return;
    const ButtonId was = pressed_;
    pressed_ = B_None;
    if (hwnd_ && GetCapture() == hwnd_) ReleaseCapture();
    Refresh();
    if (HitTest(xDip, yDip) == was) Invoke(was);
}

// ====================================================================== tray

void Ui::SetShellIcons(bool white) {
    if (!hwnd_ || !instance_ || (white == whiteIcon_ && iconDpi_ == dpi_)) return;
    const auto resource = MAKEINTRESOURCEW(white ? IDI_ASTRADESK_WHITE : IDI_ASTRADESK_DARK);
    auto load = [&](int metric) {
        const int size = GetSystemMetricsForDpi(metric, dpi_);
        return static_cast<HICON>(LoadImageW(instance_, resource, IMAGE_ICON, size, size, 0));
    };
    HICON bigTile = load(SM_CXICON), smallTile = load(SM_CXSMICON);
    if (!bigTile || !smallTile) {
        if (bigTile) DestroyIcon(bigTile);
        if (smallTile) DestroyIcon(smallTile);
        return;
    }
    const bool changed = iconDpi_ && white != whiteIcon_;
    whiteIcon_ = white;
    iconDpi_ = dpi_;
    const auto oldLarge = std::exchange(largeIcon_, bigTile);
    const auto oldSmall = std::exchange(smallIcon_, smallTile);
    SendMessageW(hwnd_, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(bigTile));
    SendMessageW(hwnd_, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(smallTile));
    if (trayAdded_) {
        NOTIFYICONDATAW nid{};
        nid.cbSize = sizeof(nid);
        nid.hWnd = hwnd_;
        nid.uID = 1;
        nid.uFlags = NIF_ICON;
        nid.hIcon = smallTile;
        if (!Shell_NotifyIconW(NIM_MODIFY, &nid)) {
            trayAdded_ = false;
            AddTrayIcon();
        }
    }
    if (oldLarge) DestroyIcon(oldLarge);
    if (oldSmall) DestroyIcon(oldSmall);
    if (changed && callbacks_.onShellTheme) callbacks_.onShellTheme();
}

void Ui::AttachShell() {
    if (shellAttached_ || !hwnd_) return;
    shellAttached_ = true;
    RegisterHotKey(hwnd_, kHotkeyStop, MOD_CONTROL | MOD_ALT | MOD_SHIFT | MOD_NOREPEAT, 'K');
    RegisterHotKey(hwnd_, kHotkeyFullscreen, MOD_CONTROL | MOD_ALT | MOD_SHIFT | MOD_NOREPEAT, 'F');
    AddTrayIcon();
}

void Ui::AddTrayIcon() {
    if (!shellAttached_ || !hwnd_ || trayAdded_) return;
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = hwnd_;
    nid.uID = 1;
    nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    nid.uCallbackMessage = kMsgTray;
    nid.hIcon = smallIcon_;
    if (!nid.hIcon) nid.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    std::wstring tip = W("tray.tip");
    if (!model_.stateLabel.empty()) tip += L" — " + W(model_.stateLabel);
    wcsncpy_s(nid.szTip, tip.substr(0, 127).c_str(), _TRUNCATE);
    if (Shell_NotifyIconW(NIM_ADD, &nid)) {
        trayAdded_ = true;
        lastTrayTip_ = WideToUtf8(tip);
    }
}

void Ui::RemoveTrayIcon() {
    if (!trayAdded_ || !hwnd_) return;
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = hwnd_;
    nid.uID = 1;
    Shell_NotifyIconW(NIM_DELETE, &nid);
    trayAdded_ = false;
}

void Ui::UpdateTrayTip() {
    if (!trayAdded_ || !hwnd_) return;
    std::wstring tip = W("tray.tip");
    if (!model_.stateLabel.empty()) tip += L" — " + W(model_.stateLabel);
    if (!model_.leaseText.empty()) tip += L" · " + W(model_.leaseText);
    const std::string key = WideToUtf8(tip);
    if (key == lastTrayTip_) return;
    lastTrayTip_ = key;
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = hwnd_;
    nid.uID = 1;
    nid.uFlags = NIF_TIP;
    wcsncpy_s(nid.szTip, tip.substr(0, 127).c_str(), _TRUNCATE);
    Shell_NotifyIconW(NIM_MODIFY, &nid);
}

// ====================================================================== window procedure

// Keep WS_OVERLAPPEDWINDOW so Windows owns snapping, system commands and caption drags.
// Only the visible caption and the client/resize boundary are custom.
LRESULT Ui::FrameHit(POINT client, SIZE size, bool maximized) const {
    if (fullscreen_) return HTCLIENT;
    const float scale = DpiScale();
    const float x = client.x / scale, y = client.y / scale;
    const float w = size.cx / scale, h = size.cy / scale;
    if (!maximized) {
        const bool left = x < 6, right = x >= w - 6;
        if (y < 5) return left ? HTTOPLEFT : right ? HTTOPRIGHT : HTTOP;
        if (y >= h - 6) return left ? HTBOTTOMLEFT : right ? HTBOTTOMRIGHT : HTBOTTOM;
        if (left) return HTLEFT;
        if (right) return HTRIGHT;
    }
    if (y >= kToolbarH) return HTCLIENT;
    if (x >= w - kCaptionW) {
        if (x >= w - 2 * kCaptionButtonW && x < w - kCaptionButtonW) return HTMAXBUTTON;
        return HTCLIENT;
    }
    return HitTest(x, y) == B_None ? HTCAPTION : HTCLIENT;
}

bool Ui::CheckNativeFrame() {
    // A non-activating tool window exercises real USER32 calculations
    // without creating a daemon, registering hotkeys or opening a desktop.
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &Ui::WndProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"AstraDeskFrameTest";
    if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
    Ui frame;
    auto hwnd = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, wc.lpszClassName, L"AstraDesk",
                                WS_OVERLAPPEDWINDOW, 64, 64, 1100, 680, nullptr, nullptr, wc.hInstance, &frame);
    if (!hwnd) return false;
    ScopeExit clean([&] {
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        DestroyWindow(hwnd);
        frame.hwnd_ = nullptr;
    });
    frame.dpi_ = GetDpiForWindow(hwnd);
    if (!frame.dpi_) return false;
    frame.instance_ = wc.hInstance;
    RECT outer{}, inner{};
    GetWindowRect(hwnd, &outer);
    GetClientRect(hwnd, &inner);
    if (inner.right != outer.right - outer.left || inner.bottom != outer.bottom - outer.top) return false;
    auto checkCorners = [&](bool rounded) {
        frame.UpdateFrame();
        const auto expected = rounded ? DWMWCP_ROUND : DWMWCP_DONOTROUND;
        if (frame.nativeCorners_) {
            DWM_WINDOW_CORNER_PREFERENCE actual{};
            if (SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &actual, sizeof(actual))) &&
                actual != expected) return false;
        }
        return frame.cornerMode_ == expected && frame.regionApplied_ == (rounded && !frame.nativeCorners_);
    };
    if (!checkCorners(true)) return false;
    HRGN probe = CreateRectRgn(0, 0, 1, 1);
    if (!probe) return false;
    ScopeExit release([&] { DeleteObject(probe); });
    auto hit = [&](int x, int y) {
        return SendMessageW(hwnd, WM_NCHITTEST, 0, MAKELPARAM(outer.left + x, outer.top + y));
    };
    auto fitted = [](RECT area, RECT view, int width, int height) {
        const LONG w = view.right - view.left, h = view.bottom - view.top;
        const LONG left = view.left - area.left, right = area.right - view.right;
        const LONG top = view.top - area.top, bottom = area.bottom - view.bottom;
        if (w <= 0 || h <= 0 || std::min({left, right, top, bottom}) < 0 ||
            std::abs(left - right) > 1 || std::abs(top - bottom) > 1) return false;
        // At least one axis fills the available area, the other rounds to the nearest pixel.
        const auto error = std::abs(int64_t{w} * height - int64_t{h} * width);
        return (left + right == 0 && error * 2 <= width) || (top + bottom == 0 && error * 2 <= height);
    };
    int themeChanges = 0;
    frame.callbacks_.onShellTheme = [&] { ++themeChanges; };
    for (UINT dpi : {96u, 120u, 144u, 192u}) {
        frame.dpi_ = dpi;
        const int before = themeChanges;
        for (bool white : {false, true, true, false}) {
            frame.SetShellIcons(white);
            if (frame.iconDpi_ != dpi || frame.whiteIcon_ != white || !frame.largeIcon_ || !frame.smallIcon_ ||
                SendMessageW(hwnd, WM_GETICON, ICON_BIG, 0) != reinterpret_cast<LRESULT>(frame.largeIcon_) ||
                SendMessageW(hwnd, WM_GETICON, ICON_SMALL, 0) != reinterpret_cast<LRESULT>(frame.smallIcon_)) return false;
        }
        if (themeChanges != before + 2) return false;
        auto px = [dpi](int dip) { return MulDiv(dip, dpi, 96); };
        // Exercise the compatibility path even when the local DWM supports corners.
        frame.UpdateRegion(true);
        if (GetWindowRgn(hwnd, probe) != COMPLEXREGION ||
            PtInRegion(probe, 0, 0) || PtInRegion(probe, inner.right - 1, 0) ||
            PtInRegion(probe, 0, inner.bottom - 1) || PtInRegion(probe, inner.right - 1, inner.bottom - 1) ||
            !PtInRegion(probe, px(8), 0) || !PtInRegion(probe, inner.right / 2, inner.bottom - 1)) return false;
        frame.UpdateRegion(false);
        if (GetWindowRgn(hwnd, probe) != ERROR) return false;
        frame.hits_ = {{B_Control, Rect(100, 8, 205, 38)}};
        const auto viewer = frame.ViewerRectPx();
        if (hit(px(150), px(25)) != HTCLIENT || hit(px(300), px(23)) != HTCAPTION ||
            hit(inner.right - px(69), px(23)) != HTMAXBUTTON || hit(1, 1) != HTTOPLEFT ||
            hit(inner.right - 1, inner.bottom - 1) != HTBOTTOMRIGHT ||
            hit(px(300), viewer.top + 1) != HTCLIENT) return false;
        RECT area{0, px(40), inner.right, inner.bottom - px(24)};
        if (!fitted(area, viewer, 1920, 1080)) return false;
        frame.detailsOpen_ = true;
        area.right -= px(static_cast<int>(kDetailsW));
        if (!fitted(area, frame.ViewerRectPx(), 1920, 1080)) return false;
        frame.detailsOpen_ = false;
    }
    frame.callbacks_.onShellTheme = {};
    frame.model_.theme = icons::DarkShell() ? "light" : "dark";
    frame.SetShellIcons(!icons::DarkShell());
    SendMessageW(hwnd, WM_THEMECHANGED, 0, 0);
    if (frame.whiteIcon_ != icons::DarkShell()) return false;
    frame.model_.theme = "system";
    int layouts = 0;
    frame.callbacks_.onLayout = [&] { ++layouts; };
    frame.dpi_ = 96;
    for (const auto size : {SIZE{931, 1032}, SIZE{760, 480}, SIZE{1024, 640}, SIZE{1820, 530}}) {
        if (!SetWindowPos(hwnd, nullptr, 0, 0, size.cx, size.cy, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE)) return false;
        const RECT area{0, 40, size.cx, size.cy - 24};
        for (const auto remote : {SIZE{1080, 1920}, SIZE{1600, 1200}, SIZE{1920, 1200}, SIZE{1920, 1080}}) {
            auto next = frame.model_;
            next.width = remote.cx;
            next.height = remote.cy;
            layouts = 0;
            frame.SetModel(next);
            if (layouts != 1 || !fitted(area, frame.ViewerRectPx(), remote.cx, remote.cy)) return false;
        }
    }
    frame.callbacks_.onLayout = {};
    GetClientRect(hwnd, &inner);
    frame.dpi_ = GetDpiForWindow(hwnd);
    if (!frame.CheckNativeFlyouts()) return false;
    frame.fullscreen_ = true;
    if (!checkCorners(false) || hit(1, 1) != HTCLIENT ||
        !fitted(inner, frame.ViewerRectPx(), frame.model_.width, frame.model_.height)) return false;
    frame.fullscreen_ = false;
    if (!checkCorners(true)) return false;

    // A ready desktop and a functioning tray used to turn shell minimize
    // requests into SW_HIDE. Run off-screen without real tray or RDP resources.
    frame.alive_ = true;
    frame.trayAdded_ = true;
    frame.model_.state = "ready";
    frame.model_.connected = true;
    frame.model_.preferences.notifyOnHide = false;
    ScopeExit reset([&] { frame.trayAdded_ = false; frame.alive_ = false; });
    const int outside = GetSystemMetrics(SM_XVIRTUALSCREEN) - inner.right - 100;
    if (!SetWindowPos(hwnd, HWND_BOTTOM, outside, 0, 0, 0, SWP_NOSIZE | SWP_SHOWWINDOW | SWP_NOACTIVATE)) return false;
    SendMessageW(hwnd, WM_ACTIVATE, WA_INACTIVE, 0);
    SendMessageW(hwnd, WM_KILLFOCUS, 0, 0);
    if (!frame.IsVisible()) return false;
    SendMessageW(hwnd, WM_SYSCOMMAND, SC_MINIMIZE, 0);
    if (!IsIconic(hwnd) || !IsWindowVisible(hwnd) || frame.IsVisible()) return false;
    ShowWindow(hwnd, SW_SHOWNOACTIVATE);
    if (!frame.IsVisible()) return false;
    auto stopping = frame.model_;
    stopping.state = "stopping";
    stopping.preferences.animations = true;
    frame.motionEnabled_ = true;
    frame.detailsOpen_ = true;
    frame.SetModel(stopping);
    if (!frame.animate_ || frame.detailsOpen_) return false;
    frame.SetStopProgress(11, true);
    if (!frame.animate_ || frame.model_.stopSeconds != 11 || !frame.model_.logoffAccepted) return false;
    frame.Invoke(B_StopInBackground);
    if (frame.animate_ || IsWindowVisible(hwnd)) return false;
    stopping.preferences.animations = false;
    frame.SetModel(stopping);
    ShowWindow(hwnd, SW_SHOWNOACTIVATE);
    frame.UpdateAnimation();
    frame.SetStopProgress(34, true);
    if (frame.animate_ || frame.model_.stopSeconds != 34) return false;
    SendMessageW(hwnd, WM_CLOSE, 0, 0);
    return IsWindow(hwnd) && !IsWindowVisible(hwnd);
}

LRESULT CALLBACK Ui::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    Ui* self = reinterpret_cast<Ui*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = static_cast<Ui*>(cs->lpCreateParams);
        self->hwnd_ = hwnd;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }
    if (self) return self->Handle(msg, wParam, lParam);
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT Ui::Handle(UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_NCCALCSIZE: {
            // The suggested maximized rect includes invisible resize margins.
            auto* r = wParam ? &reinterpret_cast<NCCALCSIZE_PARAMS*>(lParam)->rgrc[0] : reinterpret_cast<RECT*>(lParam);
            if (r && !fullscreen_ && IsZoomed(hwnd_)) {
                MONITORINFO mi{};
                mi.cbSize = sizeof(mi);
                RECT work{};
                if (GetMonitorInfoW(MonitorFromRect(r, MONITOR_DEFAULTTONEAREST), &mi) &&
                    IntersectRect(&work, r, &mi.rcWork)) *r = work;
            }
            return 0;
        }
        case WM_NCACTIVATE:
            return DefWindowProcW(hwnd_, msg, wParam, -1);
        case WM_NCHITTEST: {
            POINT p{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            RECT rc{};
            if (!ScreenToClient(hwnd_, &p) || !GetClientRect(hwnd_, &rc)) break;
            return FrameHit(p, {rc.right, rc.bottom}, IsZoomed(hwnd_) != FALSE);
        }
        case WM_NCMOUSEMOVE:
            if (wParam == HTMAXBUTTON) {
                TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE | TME_NONCLIENT, hwnd_, 0};
                TrackMouseEvent(&track);
                if (hover_ != B_Maximize) { hover_ = B_Maximize; Refresh(); }
                return 0;
            }
            [[fallthrough]];
        case WM_NCMOUSELEAVE:
            if (hover_ == B_Maximize) { hover_ = B_None; Refresh(); }
            break;
        case WM_NCLBUTTONDOWN:
        case WM_NCLBUTTONDBLCLK:
            if (wParam == HTMAXBUTTON) {
                POINT p{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
                ScreenToClient(hwnd_, &p);
                OnMouseDown(p.x / DpiScale(), p.y / DpiScale());
                return 0;
            }
            break;
        case WM_NCLBUTTONUP:
            if (wParam == HTMAXBUTTON) {
                POINT p{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
                ScreenToClient(hwnd_, &p);
                OnMouseUp(p.x / DpiScale(), p.y / DpiScale());
                return 0;
            }
            break;
        case WM_CREATE:
        case WM_THEMECHANGED:
        case WM_SETTINGCHANGE: {
            BOOL enabled = TRUE;
            SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &enabled, 0);
            motionEnabled_ = enabled != FALSE;
            UpdateAnimation();
            if (msg == WM_CREATE) return 0;
            SetShellIcons(icons::DarkShell());
            if (model_.theme == "system") {
                SetTheme();
                RefreshSettings();
            }
            Refresh();
            break;
        }
        case WM_DWMCOMPOSITIONCHANGED:
            cornerMode_ = -1;
            UpdateFrame();
            break;
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT: {
            PAINTSTRUCT ps{};
            BeginPaint(hwnd_, &ps);
            Paint();
            EndPaint(hwnd_, &ps);
            return 0;
        }
        case WM_SIZE:
            DismissFlyout();
            UpdateAnimation();
            UpdateFrame();
            // Let DefWindowProc handle SC_MINIMIZE. Hiding here would remove
            // the taskbar button. Keep the last RDP bounds and release input.
            if (wParam == SIZE_MINIMIZED) {
                if (callbacks_.onLayout) callbacks_.onLayout();
                return 0;
            }
            Layout();
            Refresh();
            return 0;
        case WM_DPICHANGED: {
            dpi_ = HIWORD(wParam);
            if (dpi_ == 0) dpi_ = 96;
            SetShellIcons(icons::DarkShell());
            if (windowTarget_) windowTarget_->SetDpi(static_cast<float>(dpi_), static_cast<float>(dpi_));
            const RECT* suggested = reinterpret_cast<const RECT*>(lParam);
            if (suggested && hwnd_) {
                SetWindowPos(hwnd_, nullptr, suggested->left, suggested->top, suggested->right - suggested->left,
                             suggested->bottom - suggested->top, SWP_NOZORDER | SWP_NOACTIVATE);
            }
            regionSize_ = {};
            UpdateFrame();
            Layout();
            return 0;
        }
        case WM_GETMINMAXINFO: {
            auto* mmi = reinterpret_cast<MINMAXINFO*>(lParam);
            if (mmi) {
                const float sc = DpiScale();
                mmi->ptMinTrackSize.x = static_cast<LONG>(760 * sc);
                mmi->ptMinTrackSize.y = static_cast<LONG>(480 * sc);
            }
            return 0;
        }
        case WM_MOUSEMOVE: {
            if (!trackingMouse_ && hwnd_) {
                TRACKMOUSEEVENT tme{};
                tme.cbSize = sizeof(tme);
                tme.dwFlags = TME_LEAVE;
                tme.hwndTrack = hwnd_;
                TrackMouseEvent(&tme);
                trackingMouse_ = true;
            }
            const float sc = DpiScale();
            OnMouseMove(GET_X_LPARAM(lParam) / sc, GET_Y_LPARAM(lParam) / sc);
            return 0;
        }
        case WM_MOUSELEAVE:
            trackingMouse_ = false;
            if (hover_ != B_None) {
                hover_ = B_None;
                Refresh();
            }
            return 0;
        case WM_LBUTTONDOWN: {
            const float sc = DpiScale();
            OnMouseDown(GET_X_LPARAM(lParam) / sc, GET_Y_LPARAM(lParam) / sc);
            return 0;
        }
        case WM_LBUTTONUP: {
            const float sc = DpiScale();
            OnMouseUp(GET_X_LPARAM(lParam) / sc, GET_Y_LPARAM(lParam) / sc);
            return 0;
        }
        case WM_MOUSEWHEEL:
            if (detailsOpen_ && !fullscreen_ && !model_.control) {
                ScrollDetails(-GET_WHEEL_DELTA_WPARAM(wParam) * (60.0f / WHEEL_DELTA));
                return 0;
            }
            break;
        case WM_KILLFOCUS:
            focusIndex_ = SIZE_MAX;
            Refresh();
            break;
        case WM_CAPTURECHANGED:
            pressed_ = B_None;
            Refresh();
            break;
        case WM_KEYDOWN:
            if (!model_.control && !fullscreen_) {
                if (wParam == VK_F2 || (wParam == VK_ESCAPE && detailsOpen_)) { ToggleDetails(); return 0; }
                if (wParam == VK_ESCAPE && mcpOpen_) { Invoke(B_Home); return 0; }
                if (wParam == VK_TAB && !hits_.empty()) {
                    const bool back = GetKeyState(VK_SHIFT) < 0;
                    const size_t n = hits_.size();
                    if (focusIndex_ >= n) focusIndex_ = back ? n - 1 : 0;
                    else focusIndex_ = (focusIndex_ + (back ? n - 1 : 1)) % n;
                    Refresh();
                    return 0;
                }
                if ((wParam == VK_RETURN || wParam == VK_SPACE) && focusIndex_ < hits_.size()) {
                    if (!(lParam & (1L << 30))) Invoke(hits_[focusIndex_].id);
                    return 0;
                }
                if (detailsOpen_) {
                    if (wParam == VK_PRIOR || wParam == VK_NEXT) {
                        ScrollDetails(wParam == VK_PRIOR ? -220.0f : 220.0f);
                        return 0;
                    }
                    if (wParam == VK_HOME || wParam == VK_END) {
                        ScrollDetails(wParam == VK_HOME ? -detailsMaxScroll_ : detailsMaxScroll_);
                        return 0;
                    }
                }
            }
            if (wParam == VK_F11) {
                ToggleFullscreen();
                if (callbacks_.onLayout) callbacks_.onLayout();
                return 0;
            }
            if (wParam == VK_ESCAPE && fullscreen_) {
                SetFullscreen(false);
                if (callbacks_.onLayout) callbacks_.onLayout();
                return 0;
            }
            break;
        case WM_HOTKEY:
            if (flyout_) return 0;
            if (wParam == kHotkeyStop) {
                Invoke(B_Stop);
            } else if (wParam == kHotkeyFullscreen) {
                ToggleFullscreen();
                if (callbacks_.onLayout) callbacks_.onLayout();
            }
            return 0;
        case WM_WTSSESSION_CHANGE: {
            DWORD session = 0;
            if (ProcessIdToSessionId(GetCurrentProcessId(), &session) && static_cast<DWORD>(lParam) == session &&
                (wParam == WTS_SESSION_LOCK || wParam == WTS_SESSION_UNLOCK) && callbacks_.onLock) {
                callbacks_.onLock(wParam == WTS_SESSION_LOCK);
            }
            return 0;
        }
        case WM_POWERBROADCAST:
            if ((wParam == PBT_APMRESUMEAUTOMATIC || wParam == PBT_APMRESUMESUSPEND) && callbacks_.onResume)
                callbacks_.onResume();
            return TRUE;
        case WM_TIMER:
            if (wParam == kTimerMotion) {
                if (animate_) Refresh();
                return 0;
            }
            if (wParam == kTimerTick) {
                if (callbacks_.onTick) callbacks_.onTick();
                if (!toastText_.empty() && NowMs() >= toastUntil_) {
                    toastText_.clear();
                    Refresh();
                }
                UpdateTrayTip();
                return 0;
            }
            break;
        case WM_CLOSE:
            // Close to tray: the seat keeps running in the background.
            if (hwnd_) {
                Hide();
                if (model_.preferences.notifyOnHide && !balloonShown_) {
                    balloonShown_ = true;
                    Balloon(i18n::Tr("tray.title"), i18n::Tr("tray.text"));
                }
            }
            return 0;
        case WM_QUERYENDSESSION:
            return TRUE;
        case WM_ENDSESSION:
            if (wParam) PostQuitMessage(0);
            return 0;
        case WM_DESTROY:
            RemoveTrayIcon();
            PostQuitMessage(0);
            return 0;
        case kMsgUiTask: {
            if (callbacks_.onTask) callbacks_.onTask();
            return 0;
        }
        case kMsgTray: {
            const UINT ev = LOWORD(lParam);
            if (ev == WM_LBUTTONUP || ev == WM_LBUTTONDBLCLK || ev == NIN_BALLOONUSERCLICK) {
                Show();
                return 0;
            }
            if (ev == WM_RBUTTONUP || ev == WM_CONTEXTMENU) {
                OpenFlyout(FlyoutKind::Tray);
                return 0;
            }
            return 0;
        }
        default:
            if (taskbarCreatedMsg_ != 0 && msg == taskbarCreatedMsg_) {
                trayAdded_ = false;
                SetShellIcons(icons::DarkShell());
                AddTrayIcon();
                return 0;
            }
            break;
    }
    return DefWindowProcW(hwnd_, msg, wParam, lParam);
}

}  // namespace astra::daemon
