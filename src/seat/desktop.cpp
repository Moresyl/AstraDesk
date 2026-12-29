#include "seat/desktop.h"

#include "core/pipe.h"
#include "seat/display.h"

#include <uiautomation.h>

namespace astra::desktop {

namespace {

std::string WindowTitle(HWND hwnd) {
    int len = GetWindowTextLengthW(hwnd);
    if (len <= 0) return {};
    std::wstring buf(static_cast<size_t>(len) + 1, L'\0');
    int got = GetWindowTextW(hwnd, buf.data(), len + 1);
    if (got <= 0) return {};
    buf.resize(static_cast<size_t>(got));
    return WideToUtf8(buf);
}

std::string ClassNameOf(HWND hwnd) {
    wchar_t buf[256]{};
    int got = GetClassNameW(hwnd, buf, 255);
    if (got <= 0) return {};
    return WideToUtf8(std::wstring_view(buf, static_cast<size_t>(got)));
}

WindowInfo Describe(HWND hwnd, HWND foreground) {
    WindowInfo info;
    info.hwnd = hwnd;
    GetWindowThreadProcessId(hwnd, &info.pid);
    info.title = WindowTitle(hwnd);
    info.className = ClassNameOf(hwnd);
    RECT rc{};
    if (GetWindowRect(hwnd, &rc)) {
        info.x = rc.left;
        info.y = rc.top;
        info.width = rc.right - rc.left;
        info.height = rc.bottom - rc.top;
    }
    info.visible = IsWindowVisible(hwnd) != FALSE;
    info.minimized = IsIconic(hwnd) != FALSE;
    info.maximized = IsZoomed(hwnd) != FALSE;
    info.foreground = hwnd == foreground;
    info.responding = IsHungAppWindow(hwnd) == FALSE;
    return info;
}

bool Matches(const WindowInfo& w, const std::string& titlePattern, DWORD pid) {
    if (pid != 0 && w.pid != pid) return false;
    if (titlePattern.empty()) return true;
    const auto label = Utf8ToWide(w.title);
    const auto needle = Utf8ToWide(titlePattern);
    return !needle.empty() && !label.empty() &&
           FindStringOrdinal(FIND_FROMSTART, label.data(), static_cast<int>(label.size()),
                             needle.data(), static_cast<int>(needle.size()), TRUE) >= 0;
}

}  // namespace

std::vector<WindowInfo> ListWindows(bool visibleOnly, DWORD pid, const std::string& title) {
    display::MakeThreadDpiAware();
    HWND foreground = GetForegroundWindow();
    std::vector<WindowInfo> windows;
    struct ListState {
        std::vector<WindowInfo>* out;
        bool visibleOnly;
        HWND foreground;
        DWORD pid;
        const std::string* pattern;
    } state{&windows, visibleOnly, foreground, pid, &title};
    EnumWindows(
        [](HWND hwnd, LPARAM lp) -> BOOL {
            auto* s = reinterpret_cast<ListState*>(lp);
            if (s->visibleOnly && !IsWindowVisible(hwnd)) return TRUE;
            // Skip tool windows and untitled top-level shells.
            LONG_PTR exStyle = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
            if (exStyle & WS_EX_TOOLWINDOW) return TRUE;
            DWORD owner = 0;
            if (s->pid && (!GetWindowThreadProcessId(hwnd, &owner) || s->pid != owner)) return TRUE;
            WindowInfo info = Describe(hwnd, s->foreground);
            if (info.title.empty() && !GetWindow(hwnd, GW_OWNER)) return TRUE;
            if (!Matches(info, *s->pattern, s->pid)) return TRUE;
            if (info.width <= 0 || info.height <= 0) return TRUE;
            s->out->push_back(std::move(info));
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&state));
    return windows;
}

std::optional<WindowInfo> ForegroundWindow() {
    HWND hwnd = GetForegroundWindow();
    if (!hwnd) return std::nullopt;
    return Describe(hwnd, hwnd);
}

std::optional<WindowInfo> FindWindow(const std::string& titlePattern, DWORD pid, bool includeHidden) {
    HWND foreground = GetForegroundWindow();
    struct Search {
        const std::string* pattern;
        DWORD pid;
        HWND foreground;
        bool includeHidden;
        std::optional<WindowInfo> found;
    } search{&titlePattern, pid, foreground, includeHidden, std::nullopt};
    EnumWindows(
        [](HWND hwnd, LPARAM lp) -> BOOL {
            auto* s = reinterpret_cast<Search*>(lp);
            if (!s->includeHidden && !IsWindowVisible(hwnd)) return TRUE;
            WindowInfo info = Describe(hwnd, s->foreground);
            if (info.title.empty() && s->pattern->empty() == false) return TRUE;
            if (Matches(info, *s->pattern, s->pid)) {
                s->found = std::move(info);
                return FALSE;
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&search));
    return search.found;
}

namespace {

// EnumWindows is scoped to the calling desktop. A handle alone must never let
// a caller reach another desktop or Windows shell surfaces.
struct Stacking {
    bool found = false;
    HWND above = nullptr;
    HWND topmostAbove = nullptr;
};

Stacking OnDesktop(HWND hwnd, bool checkStack = false) {
    struct Probe {
        HWND target;
        bool inspect;
        bool topmost;
        RECT bounds;
        Stacking stack;
    } probe{hwnd, checkStack, (GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0, {}, {}};
    if (checkStack && !GetWindowRect(hwnd, &probe.bounds)) return {};
    EnumWindows([](HWND candidate, LPARAM param) -> BOOL {
        auto& p = *reinterpret_cast<Probe*>(param);
        if (candidate == p.target) {
            p.stack.found = true;
            return FALSE;
        }
        if (!p.inspect || !IsWindowVisible(candidate) || IsIconic(candidate) ||
            GetWindow(candidate, GW_OWNER) == p.target) return TRUE;
        RECT bounds{}, overlap{};
        if (!GetWindowRect(candidate, &bounds) || !IntersectRect(&overlap, &bounds, &p.bounds)) return TRUE;
        const bool topmost = (GetWindowLongPtrW(candidate, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
        if (topmost && !p.topmost && !p.stack.topmostAbove) p.stack.topmostAbove = candidate;
        if (topmost == p.topmost && !p.stack.above) p.stack.above = candidate;
        return TRUE;
    }, reinterpret_cast<LPARAM>(&probe));
    return probe.stack;
}

bool Eligible(HWND hwnd, DWORD pid) {
    DWORD owner = 0;
    if (!hwnd || hwnd == GetDesktopWindow() || hwnd == GetShellWindow() || !IsWindowVisible(hwnd) ||
        !GetWindowThreadProcessId(hwnd, &owner) || !owner || pid != owner || GetAncestor(hwnd, GA_ROOT) != hwnd)
        return false;
    const auto kind = ClassNameOf(hwnd);
    return !kind.empty() && kind != "Shell_TrayWnd" && kind != "Shell_SecondaryTrayWnd" &&
           kind != "Progman" && kind != "WorkerW" && kind != "#32769" && OnDesktop(hwnd).found;
}

bool Focus(HWND hwnd) {
    if (GetForegroundWindow() == hwnd && !IsIconic(hwnd)) return true;
    const bool restoring = IsIconic(hwnd) && ShowWindowAsync(hwnd, SW_RESTORE);
    // Avoid synthetic keystrokes on focus denial. Windows may refuse a request
    // from a background thread, so confirm the foreground HWND after dispatch.
    return SetForegroundWindow(hwnd) != FALSE || restoring || GetForegroundWindow() == hwnd;
}

}  // namespace

bool ValidWindowAction(const Json& req, bool legacyFocus) {
    auto integral = [&](const char* key, int64_t min, int64_t max) {
        const auto* value = req.find(key);
        return value && value->isInt() && value->asInt() >= min && value->asInt() <= max;
    };
    if ((!legacyFocus || req.contains("hwnd")) && !integral("hwnd", 1, 9007199254740991LL)) return false;
    if ((!legacyFocus || req.contains("pid")) && !integral("pid", 1, MAXDWORD)) return false;
    const auto action = legacyFocus ? "focus" : req.str("action");
    if (legacyFocus) {
        if (req.contains("action") || !(req.contains("hwnd") || req.contains("pid") || req.contains("title"))) return false;
        const auto title = req.str("title");
        if (req.contains("title") && (title.empty() || title.size() > 4096 || title.find('\0') != std::string::npos))
            return false;
    } else if (req.contains("title")) return false;
    if (action == "move") {
        const bool resize = req.contains("width") || req.contains("height");
        return integral("x", -32768, 32767) && integral("y", -32768, 32767) &&
               (!resize || (integral("width", 1, 16384) && integral("height", 1, 16384)));
    }
    if (req.contains("width") || req.contains("height") || req.contains("x") || req.contains("y")) return false;
    return action == "focus" || action == "raise" || action == "minimize" || action == "maximize" ||
           action == "restore" || action == "close";
}

Json WindowAction(const Json& req, const std::function<bool()>& active, bool legacyFocus) {
    if (!ValidWindowAction(req, legacyFocus)) return MakeError("invalid window action or target", "bad_arg");
    display::MakeThreadDpiAware();
    const auto action = legacyFocus ? "focus" : req.str("action");
    const auto changed = [] { return MakeError("window or desktop changed", "target_changed"); };
    auto pid = static_cast<DWORD>(req.intVal("pid"));
    HWND hwnd = reinterpret_cast<HWND>(static_cast<intptr_t>(req.intVal("hwnd")));
    if (!hwnd) {
        const auto windows = ListWindows(true, pid, req.str("title"));
        if (windows.empty()) return MakeError("window not found", "not_found");
        if (windows.size() != 1) return MakeError("multiple windows matched, supply hwnd", "ambiguous");
        hwnd = windows.front().hwnd;
        pid = windows.front().pid;
    } else if (!pid && !GetWindowThreadProcessId(hwnd, &pid)) return changed();
    if (!Eligible(hwnd, pid) || !active()) return changed();
    const auto before = Describe(hwnd, GetForegroundWindow());
    if (!Matches(before, req.str("title"), pid)) return changed();
    const int x = static_cast<int>(req.intVal("x")), y = static_cast<int>(req.intVal("y"));
    const int w = static_cast<int>(req.intVal("width", before.width));
    const int h = static_cast<int>(req.intVal("height", before.height));
    if (action == "move") {
        if (before.minimized || before.maximized) return MakeError("restore the window before moving", "window_state");
        if (w <= 0 || h <= 0 || w > 65536 || h > 65536) return MakeError("invalid window bounds", "bad_arg");
        const RECT desired{x, y, x + w, y + h};
        if (!MonitorFromRect(&desired, MONITOR_DEFAULTTONULL))
            return MakeError("window would be outside the desktop", "bad_arg");
    }
    if (!Eligible(hwnd, pid) || !active()) return changed();
    bool sent = false;
    constexpr UINT flags = SWP_ASYNCWINDOWPOS | SWP_NOACTIVATE;
    if (action == "focus") sent = Focus(hwnd);
    else if (action == "raise") sent = SetWindowPos(hwnd, HWND_TOP, 0, 0, 0, 0, flags | SWP_NOMOVE | SWP_NOSIZE) != FALSE;
    else if (action == "move") sent = SetWindowPos(hwnd, nullptr, x, y, w, h,
        flags | SWP_NOZORDER | (req.contains("width") ? 0 : SWP_NOSIZE)) != FALSE;
    else if (action == "close") sent = PostMessageW(hwnd, WM_CLOSE, 0, 0) != FALSE;
    else {
        const int cmd = action == "restore" ? SW_RESTORE : action == "minimize" ? SW_MINIMIZE : SW_MAXIMIZE;
        sent = ShowWindowAsync(hwnd, cmd) != FALSE;
    }
    if (!sent) return MakeError("window request refused", action == "focus" ? "focus_failed" : "window_refused");
    Json result{{"action", action}, {"hwnd", reinterpret_cast<intptr_t>(hwnd)}, {"pid", pid},
                {"dispatched", true}, {"verified", false}};
    const auto deadline = NowMs() + 700;
    while (active()) {
        DWORD current = 0;
        if (!GetWindowThreadProcessId(hwnd, &current) || current != pid) {
            if (action == "close") {
                result["verified"] = true;
                result["closed"] = true;
                return MakeOk(std::move(result));
            }
            break;
        }
        if (action != "close") {
            const auto now = Describe(hwnd, GetForegroundWindow());
            if (now.pid != pid || !now.visible) break;
            if (action == "raise") {
                const auto z = OnDesktop(hwnd, true);
                if (!z.found) break;
                result["raised"] = !now.minimized && !z.above;
                result.erase("coveredBy");
                result.erase("topmostAbove");
                if (z.above) result["coveredBy"] = reinterpret_cast<intptr_t>(z.above);
                if (z.topmostAbove) result["topmostAbove"] = reinterpret_cast<intptr_t>(z.topmostAbove);
            }
            const bool matched = action == "focus" ? now.foreground && !now.minimized :
                action == "move" ? now.x == x && now.y == y && now.width == w && now.height == h :
                action == "raise" ? result.boolVal("raised") :
                action == "restore" ? !now.minimized && (before.minimized || !now.maximized) :
                action == "maximize" ? now.maximized : now.minimized;
            if (matched) {
                if (legacyFocus) return MakeOk(ToJson(now));
                result["verified"] = true;
                result["window"] = ToJson(now);
                return MakeOk(std::move(result));
            }
        }
        if (NowMs() >= deadline) break;
        Sleep(25);
    }
    return MakeError("request dispatched but not confirmed, inspect before retrying",
                     "window_unconfirmed", std::move(result));
}

std::optional<WindowInfo> WaitForWindow(const std::string& titlePattern, DWORD pid, int timeoutMs) {
    uint64_t deadline = NowMs() + static_cast<uint64_t>(std::max(timeoutMs, 0));
    for (;;) {
        auto found = FindWindow(titlePattern, pid, false);
        if (found) return found;
        if (timeoutMs <= 0 || NowMs() >= deadline) return std::nullopt;
        Sleep(100);
    }
}

std::string FocusedElementName() {
    // UI Automation is initialized per thread as MTA (the seat host is MTA).
    const HRESULT co = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(co) && co != RPC_E_CHANGED_MODE) return {};
    ScopeExit uninit([co] {
        if (SUCCEEDED(co)) CoUninitialize();
    });
    ComPtr<IUIAutomation> automation;
    const HRESULT hr = CoCreateInstance(CLSID_CUIAutomation, nullptr, CLSCTX_INPROC_SERVER, __uuidof(IUIAutomation),
                          reinterpret_cast<void**>(automation.put()));
    if (FAILED(hr) || !automation) return {};
    ComPtr<IUIAutomationElement> focused;
    if (FAILED(automation->GetFocusedElement(focused.put())) || !focused) return {};
    BOOL password = FALSE;
    if (FAILED(focused->get_CurrentIsPassword(&password))) return {};
    if (password) return "[password]";
    BSTR name = nullptr;
    if (FAILED(focused->get_CurrentName(&name)) || !name) return {};
    std::wstring value(name, SysStringLen(name));
    SysFreeString(name);
    BSTR controlType = nullptr;
    std::wstring type;
    if (SUCCEEDED(focused->get_CurrentLocalizedControlType(&controlType)) && controlType) {
        type.assign(controlType, SysStringLen(controlType));
        SysFreeString(controlType);
    }
    std::string out = WideToUtf8(value);
    if (!type.empty()) out = "[" + WideToUtf8(type) + "] " + out;
    return out;
}

Json ToJson(const WindowInfo& info) {
    Json j = Json::object();
    j["hwnd"] = static_cast<int64_t>(reinterpret_cast<intptr_t>(info.hwnd));
    j["pid"] = static_cast<int64_t>(info.pid);
    j["title"] = info.title;
    j["className"] = info.className;
    Json rect = Json::object();
    rect["x"] = info.x;
    rect["y"] = info.y;
    rect["width"] = info.width;
    rect["height"] = info.height;
    j["rect"] = std::move(rect);
    j["visible"] = info.visible;
    j["minimized"] = info.minimized;
    j["maximized"] = info.maximized;
    j["foreground"] = info.foreground;
    j["responding"] = info.responding;
    return j;
}

Json Observe(bool includeWindows, int maxWindows) {
    Json j = Json::object();
    if (includeWindows) {
        Json arr = Json::array();
        auto windows = ListWindows(true);
        std::stable_sort(windows.begin(), windows.end(), [](const WindowInfo& a, const WindowInfo& b) {
            if (a.foreground != b.foreground) return a.foreground;
            return a.title < b.title;
        });
        int count = 0;
        for (const auto& w : windows) {
            if (maxWindows > 0 && count >= maxWindows) break;
            arr.push(ToJson(w));
            ++count;
        }
        j["windows"] = std::move(arr);
    }
    if (auto foreground = ForegroundWindow()) j["foreground"] = ToJson(*foreground);
    j["focused"] = FocusedElementName();
    POINT cursor{};
    if (GetCursorPos(&cursor)) {
        Json c = Json::object();
        c["x"] = static_cast<int>(cursor.x);
        c["y"] = static_cast<int>(cursor.y);
        j["cursor"] = std::move(c);
    }
    auto info = display::Measure();
    Json screen = Json::object();
    screen["width"] = info.width;
    screen["height"] = info.height;
    screen["scale"] = info.scale;
    j["screen"] = std::move(screen);
    j["timestamp"] = IsoTimeNow();
    return j;
}

}  // namespace astra::desktop
