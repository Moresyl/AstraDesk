#pragma once

#include "core/common.h"
#include "core/json.h"

#include <ocidl.h>

namespace astra::selftest { struct ViewerReplay; }

namespace astra::rdp {

inline constexpr int kDisplayDriverFailure = 17;  // ExtendedDisconnectReason, not the event DISPID

/// How a seat should be created. Kept for reconnects; a display change replaces size/scale.
struct ViewerOptions {
    int width = 1280;
    int height = 720;
    bool smartSizing = true;
    bool audio = false;
    bool shareClipboard = false;
    bool captureWindowsKeys = false;
    bool graphicsCompatibility = false;
    std::optional<int> scaleFactor;
    bool promptForCredentials = false;
};

struct ViewerCallbacks {
    std::function<void()> onConnecting;
    std::function<void()> onConnected;
    std::function<void()> onLoginComplete;
    std::function<void(int)> onDisconnected;
    std::function<void(int)> onLogonError;
    std::function<void(int)> onFatalError;
    std::function<void(int, int)> onRemoteSizeChanged;
    std::function<void()> onAuthPrompt;
    std::function<void()> onAutoReconnecting;
    std::function<void()> onAutoReconnected;
};

/// Hosts the Remote Desktop ActiveX control (MsRdpClient10NotSafeForScripting) inside a
/// child window of the caller's window, driving it through IDispatch and its extended
/// COM interfaces. The control is the only way on Windows to create a second interactive
/// session that belongs to the same user ("child session").
///
/// Must be created and used on a single STA thread that pumps messages.
class RdpViewer {
public:
    RdpViewer();
    ~RdpViewer();
    RdpViewer(const RdpViewer&) = delete;
    RdpViewer& operator=(const RdpViewer&) = delete;

    bool Create(HWND parent, int x, int y, int w, int h, std::string* error = nullptr);
    void Destroy();
    bool Valid() const { return control_.Get() != nullptr; }
    HWND Hwnd() const { return host_; }
    HWND Parent() const { return parent_; }
    HWND ControlHwnd() const { return controlHwnd_; }

    void SetBounds(int x, int y, int w, int h);
    void Show(bool show);
    bool IsVisible() const;

    /// -1 = unavailable, 0 = disconnected, 1 = connected, 2 = connecting.
    int ConnectionState() const;
    bool LoginCompleted() const { return loginCompleted_; }

    bool Connect(const ViewerOptions& options, std::string* error = nullptr);
    void Disconnect();
    void SetInputEnabled(bool enabled);
    bool InputEnabled() const { return inputEnabled_; }
    bool IsConnected() const { return ConnectionState() == 1; }

    /// Requests a new display size through Remote Desktop's display-control channel.
    bool UpdateDisplay(int width, int height, int scale, std::string* error = nullptr);

    /// Read the numeric reason once, before the next Connect can clear it.
    int ExtendedDisconnectReason() const;
    std::string DescribeDisconnect(int reason, int extended) const;

    void SetCallbacks(ViewerCallbacks callbacks);
    int LastDisconnectReason() const { return lastReason_; }

    Json Status() const;

private:
    friend struct astra::selftest::ViewerReplay;
    void HandleEvent(DISPID dispId, DISPPARAMS* params, VARIANT* result);

    HWND parent_ = nullptr;
    HWND host_ = nullptr;
    HWND controlHwnd_ = nullptr;
    ComPtr<IDispatch> control_;
    ComPtr<IConnectionPoint> connectionPoint_;
    DWORD cookie_ = 0;
    IDispatch* sink_ = nullptr;
    ViewerCallbacks callbacks_;
    ViewerOptions options_;
    bool inputEnabled_ = false;
    bool loginCompleted_ = false;
    int lastReason_ = 0;
};

}  // namespace astra::rdp
