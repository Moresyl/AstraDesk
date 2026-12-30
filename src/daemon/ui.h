#pragma once

#include "core/common.h"
#include "core/json.h"
#include "core/settings.h"
#include "mcp/clients.h"
#include "update/update.h"

#include <d2d1.h>
#include <dwrite_2.h>
#include <memory>

// Direct2D + DirectWrite main window. Paints the toolbar, home screen, status bar and
// details panel, hosts the tray icon and global hotkeys, and owns the child area where
// the RDP viewer is placed. All UI state arrives as a plain UiModel snapshot.

namespace astra::daemon {

struct UiCheck {
    std::string level;  // "pass" | "warn" | "fail"
    std::string name;
    std::string detail;
    std::string fix;
    bool operator==(const UiCheck&) const = default;
};

struct UiModel {
    std::string state = "stopped";
    std::string stateLabel;
    std::string message;
    uint64_t stopSeconds = 0;
    bool logoffAccepted = false;
    DWORD sessionId = 0;
    DWORD hostPid = 0;
    bool connected = false;
    bool viewerUnknown = false;
    bool control = false;
    std::string hostStatus;
    std::string seatDesktop = "offline";
    std::string theme = "system";
    ViewerPreferences preferences;
    update::State updateState = update::State::Idle;
    std::string updateVersion;
    std::string slot = "unknown";
    DWORD childId = 0;
    uint32_t disconnects = 0;
    bool SlotBlocked() const { return doctorReady && (slot == "other" || slot == "unknown"); }
    bool elevated = false;
    bool english = false;
    bool guardInstalled = false;
    int width = 1920, height = 1080, scale = 100;
    bool locked = false;
    std::string displayText;
    std::string startupText;
    std::string leaseText;
    std::string guardText;
    std::string channel;
    std::string user;
    std::string logPath;
    std::string stateDir;
    DWORD daemonPid = 0;
    bool doctorReady = false;
    bool doctorOk = true;
    int doctorFailures = 0;
    int doctorWarnings = 0;
    std::vector<UiCheck> doctorChecks;
    std::string version;
    bool operator==(const UiModel&) const = default;
};

struct UiCallbacks {
    std::function<void()> onStart;
    std::function<void()> onStop;
    std::function<void()> onToggleControl;
    std::function<void()> onReconnect;
    std::function<void()> onSignIn;
    std::function<void(std::string, bool)> onCopyConfig;
    std::function<void(std::string)> onTheme;
    std::function<void()> onShellTheme;
    std::function<bool(const ViewerPreferences&)> onPreferences;
    std::function<void()> onCheckUpdate;
    std::function<void()> onSetup;
    std::function<void()> onRecheck;
    std::function<void(Json)> onDisplay;
    std::function<void()> onCopyLog;
    std::function<void()> onOpenLog;
    std::function<void(bool zh)> onLanguage;
    std::function<void()> onQuit;
    std::function<void()> onLayout;
    std::function<void()> onTick;
    std::function<void(bool)> onLock;
    std::function<void()> onResume;
    std::function<void()> onTask;
};

// Wake-up only. Closures are held in a private queue, never in a window message.
inline constexpr UINT kMsgUiTask = WM_APP + 1;

class Ui {
public:
    Ui();
    ~Ui();
    Ui(const Ui&) = delete;
    Ui& operator=(const Ui&) = delete;

    bool Create(HINSTANCE instance, UiCallbacks callbacks, int initialShow, std::string* error,
                bool attachShell = true);
    void Destroy();
    void RunMessageLoop();

    bool HasFlyout() const { return flyout_ != nullptr; }
    HWND Hwnd() const { return hwnd_; }
    void SetModel(const UiModel& model);
    void SetStopProgress(uint64_t seconds, bool accepted);
    void Refresh();
    void Show();
    void Hide();
    bool IsVisible() const;
    void SetFullscreen(bool on);
    void ToggleFullscreen();
    bool Fullscreen() const { return fullscreen_; }
    void Toast(const std::string& text);
    void Balloon(const std::string& title, const std::string& text);
    RECT ViewerRectPx() const;
    bool RenderFlyoutPreview(const UiModel& model, ID2D1RenderTarget* target, std::string_view name);
    static bool CheckNativeFrame();
    // Render the live layout into an off-screen target without creating a window or registering hotkeys.
    bool RenderPreview(const UiModel& model, ID2D1RenderTarget* target, bool details, bool bottom = false, bool mcp = false);

private:
    static constexpr float kToolbarH = 40.0f;
    static constexpr float kCaptionButtonW = 42.0f;
    static constexpr float kCaptionW = 3 * kCaptionButtonW;
    static constexpr float kStatusH = 24.0f;
    enum ButtonId {
        B_None = 0,
        B_Start,
        B_Stop,
        B_StopInBackground,
        B_Control,
        B_Fullscreen,
        B_Reconnect,
        B_SignIn,
        B_Settings,
        B_Sidebar,
        B_Home,
        B_Mcp,
        B_Diagnostics,
        B_DesktopTools,
        B_ReadOnly,
        B_ClientFirst,
        B_ClientLast = B_ClientFirst + static_cast<int>(std::size(mcp::kClients)) - 1,
        B_Minimize,
        B_Maximize,
        B_CloseWindow,
        B_Setup,
        B_Recheck,
        B_CopyLog,
        B_OpenLog,
        B_Display,
        B_CloseDetails,
        B_CheckSlot,
        B_GuideControl,
        B_GuideAgent,
        B_GuideDisplay,
        B_GuideBackground,
    };

    enum class Icon {
        None, Logo, Sidebar, Back, Up, Monitor, Plug, Activity, Language, Moon, Sun, Chevron, Arrow, Refresh, Play,
        Close, Copy, Eye, Stop, Expand, Settings, Check, Lock,
    };
    struct Palette {
        uint32_t bg, panel, selected, hover, border, line, text, secondary, muted, accent, ok, warn, fail;
    };
    void SetTheme();
    void RefreshSettings(bool settingsOnly = false);
    void ResetInput();
    void SelectFonts();
    void PrepareText();
    ComPtr<IDWriteTextLayout> TextLayout(const std::wstring& text, IDWriteTextFormat* tf, float w, float h);
    ID2D1SolidColorBrush* Brush(uint32_t color, float alpha = 1);
    void Glyph(Icon icon, float cx, float cy, float size, uint32_t color);
    void PaintCaption(float width);
    float PaintControl(float x);
    void UpdateFrame();
    void UpdateRegion(bool rounded);
    void UpdateAnimation();
    void PaintProgress(float cx, float cy);
    LRESULT FrameHit(POINT client, SIZE size, bool maximized) const;
    enum class FlyoutKind { Settings, Display, Tray, Stop, Quit };
    struct Flyout;
    std::shared_ptr<Flyout> flyout_;
    void OpenFlyout(FlyoutKind kind, ButtonId anchor = B_None);
    void DismissFlyout();
    bool CheckNativeFlyouts();
    void RequestStop(bool quit);
    void PaintSidebar(float width, float height);
    void PaintMcp(const D2D1_RECT_F& area);
    void PaintDesktop(const D2D1_RECT_F& content);
    void PaintGuide(const D2D1_RECT_F& area);
    void PaintMark(float cx, float cy, float size, bool busy);

    struct Hit {
        ButtonId id = B_None;
        D2D1_RECT_F rect{};
    };

    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT Handle(UINT msg, WPARAM wParam, LPARAM lParam);

    bool CreateDeviceResources();
    void DiscardDeviceResources();
    void CreateTextFormats();
    bool Paint();
    void PaintToolbar(float widthDip, bool viewer, float sidebar);
    void PaintStatusBar(float widthDip, float heightDip);
    void PaintDetails(const D2D1_RECT_F& content, bool page);
    void Layout();
    float DpiScale() const { return dpi_ / 96.0f; }

    // D2D helpers (all in DIP coordinates).
    void FillRect(const D2D1_RECT_F& r, uint32_t rgb, float alpha = 1.0f);
    void FillRound(const D2D1_RECT_F& r, float radius, uint32_t rgb, float alpha = 1.0f);
    void StrokeRound(const D2D1_RECT_F& r, float radius, uint32_t rgb, float alpha = 1.0f, float width = 1.0f);
    void DrawTextRect(const std::wstring& text, IDWriteTextFormat* tf, const D2D1_RECT_F& r, uint32_t rgb,
                      float alpha = 1.0f, DWRITE_TEXT_ALIGNMENT align = DWRITE_TEXT_ALIGNMENT_LEADING,
                      DWRITE_PARAGRAPH_ALIGNMENT valign = DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    float MeasureHeight(const std::wstring& text, IDWriteTextFormat* tf, float width);
    float MeasureWidth(const std::wstring& text, IDWriteTextFormat* tf);
    bool DrawButton(ButtonId id, const std::wstring& label, const D2D1_RECT_F& r, bool enabled, bool primary,
                    bool active = false, bool danger = false, Icon icon = Icon::None, bool ghost = false);
    void DrawKeyValue(float x, float& y, float width, const std::wstring& label, const std::wstring& value);

    // Input
    ButtonId HitTest(float xDip, float yDip) const;
    void Invoke(ButtonId id);
    void ToggleDetails();
    void ScrollDetails(float delta);
    void AddTrayIcon();
    void SetShellIcons(bool white);
    void AttachShell();
    void RemoveTrayIcon();
    void UpdateTrayTip();
    void OnMouseMove(float xDip, float yDip);
    void OnMouseDown(float xDip, float yDip);
    void OnMouseUp(float xDip, float yDip);

    HINSTANCE instance_ = nullptr;
    HWND hwnd_ = nullptr;
    DWORD threadId_ = 0;
    UiCallbacks callbacks_;
    UiModel model_;
    bool alive_ = false;

    UINT dpi_ = 96;
    bool fullscreen_ = false;
    bool regionApplied_ = false;
    bool nativeCorners_ = false;
    int cornerMode_ = -1;
    SIZE regionSize_{};
    bool animate_ = false;
    bool motionEnabled_ = true;
    uint64_t motionStart_ = 0;
    bool dark_ = false;
    ButtonId guide_ = B_GuideControl;
    bool mcpOpen_ = false;
    bool readOnly_ = false;
    Palette p_{};
    bool detailsOpen_ = false;
    float detailsScroll_ = 0;
    float detailsMaxScroll_ = 0;
    size_t focusIndex_ = SIZE_MAX;
    WINDOWPLACEMENT savedPlacement_{};
    bool hasSavedPlacement_ = false;

    ComPtr<ID2D1Factory> d2d_;
    ComPtr<IDWriteFactory> dwrite_;
    ComPtr<IDWriteFontCollection> systemFonts_;
    ComPtr<IDWriteRenderingParams2> textParams_;
    const wchar_t* cjk_ = L"Microsoft YaHei UI";
    ComPtr<ID2D1HwndRenderTarget> windowTarget_;
    ComPtr<ID2D1SolidColorBrush> brush_;
    ComPtr<ID2D1StrokeStyle> roundStroke_;
    ComPtr<ID2D1RenderTarget> rt_;
    ComPtr<IDWriteTextFormat> tfTitle_;
    ComPtr<IDWriteTextFormat> tfBrand_;
    ComPtr<IDWriteTextFormat> tfTagline_;
    ComPtr<IDWriteTextFormat> tfBody_;
    ComPtr<IDWriteTextFormat> tfSmall_;
    ComPtr<IDWriteTextFormat> tfWrap_;
    ComPtr<IDWriteTextFormat> tfButton_;
    ComPtr<IDWriteTextFormat> tfState_;
    ComPtr<IDWriteTextFormat> tfPanel_;

    std::vector<Hit> hits_;
    ButtonId hover_ = B_None;
    ButtonId pressed_ = B_None;
    bool trackingMouse_ = false;

    std::wstring toastText_;
    uint64_t toastUntil_ = 0;
    bool trayAdded_ = false;
    HICON largeIcon_ = nullptr;
    HICON smallIcon_ = nullptr;
    UINT iconDpi_ = 0;
    bool whiteIcon_ = false;
    bool shellAttached_ = false;
    bool balloonShown_ = false;
    UINT taskbarCreatedMsg_ = 0;

    std::string lastTrayTip_;
};

}  // namespace astra::daemon
