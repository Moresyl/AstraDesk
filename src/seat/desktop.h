#pragma once

#include "core/common.h"
#include "core/json.h"

// Desktop observation and window management for the seat's session. Window
// enumeration is Win32; UI Automation supplies the focused element and is used
// to read the foreground window's content when asked.
namespace astra::desktop {

struct WindowInfo {
    HWND hwnd = nullptr;
    DWORD pid = 0;
    std::string title;
    std::string className;
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;
    bool visible = false;
    bool minimized = false;
    bool maximized = false;
    bool foreground = false;
    bool responding = true;
};

std::vector<WindowInfo> ListWindows(bool visibleOnly = true, DWORD pid = 0, const std::string& title = {});
std::optional<WindowInfo> ForegroundWindow();
std::optional<WindowInfo> FindWindow(const std::string& titlePattern, DWORD pid, bool includeHidden = false);

/// Enforce the same operation-specific selectors on CLI, MCP and seat requests.
bool ValidWindowAction(const Json& request, bool legacyFocus = false);
Json WindowAction(const Json& request, const std::function<bool()>& active, bool legacyFocus = false);

/// Waits until a window matching the title pattern (case-insensitive substring) and,
/// when nonzero, the pid exists. timeoutMs <= 0 means "look once".
std::optional<WindowInfo> WaitForWindow(const std::string& titlePattern, DWORD pid, int timeoutMs);

/// Name of the element with keyboard focus according to UI Automation (empty on failure).
std::string FocusedElementName();

Json ToJson(const WindowInfo& info);

// Read a bounded UI Automation control tree. No Value or Text patterns are read.
// Production calls pass the foreground window and require it to stay in front.
Json InspectElements(HWND window, int maxNodes, int maxDepth, bool requireForeground = true,
                     bool includeActions = false);

// Read the control tree and then capture its foreground screen rectangle. The
// screenshot callback receives a newly constructed inline-only request.
using CaptureImage = std::function<Json(const Json&, const std::function<bool()>&)>;
Json InspectWindow(HWND window, const Json& request, const std::function<bool()>& active,
                   const CaptureImage& capture, bool requireForeground = true);

/// Match an exact UIA name or automation ID in a bounded foreground tree.
/// Mutations also require an expected HWND and PID and a unique, enabled target.
/// Only local selftests use a fixture instead of the foreground window.
Json TargetElement(HWND window, const Json& request, bool mutate, const std::function<bool()>& active,
                   bool requireForeground = true);

/// JSON: {windows, foreground?, focused, cursor{x,y}, screen{width,height}, timestamp}.
Json Observe(bool includeWindows = true, int maxWindows = 100);

}  // namespace astra::desktop
