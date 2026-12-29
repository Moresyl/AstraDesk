#include "seat/input.h"

#include "core/log.h"

#include <array>

namespace astra::input {

namespace {

std::mutex g_mu;
thread_local const std::function<bool(const INPUT&)>* t_sink = nullptr;
bool g_autoShift = false;
std::vector<KeyName> g_heldKeys;  // pressed through this module, in press order
std::array<bool, 3> g_heldButtons{false, false, false};

bool IsExtendedKey(WORD vk) {
    switch (vk) {
        case VK_UP:
        case VK_DOWN:
        case VK_LEFT:
        case VK_RIGHT:
        case VK_HOME:
        case VK_END:
        case VK_PRIOR:
        case VK_NEXT:
        case VK_INSERT:
        case VK_DELETE:
        case VK_DIVIDE:
        case VK_NUMLOCK:
        case VK_RCONTROL:
        case VK_RMENU:
        case VK_LWIN:
        case VK_RWIN:
        case VK_APPS:
        case VK_SNAPSHOT:
        case VK_BROWSER_BACK:
        case VK_BROWSER_FORWARD:
        case VK_BROWSER_REFRESH:
        case VK_VOLUME_MUTE:
        case VK_VOLUME_DOWN:
        case VK_VOLUME_UP:
        case VK_MEDIA_NEXT_TRACK:
        case VK_MEDIA_PREV_TRACK:
        case VK_MEDIA_STOP:
        case VK_MEDIA_PLAY_PAUSE:
            return true;
        default:
            return false;
    }
}

int ButtonIndex(const std::string& button) {
    std::string b = Lower(Trim(button));
    if (b.empty() || b == "left" || b == "l") return 0;
    if (b == "right" || b == "r") return 1;
    if (b == "middle" || b == "m" || b == "wheel") return 2;
    return -1;
}

DWORD ButtonDownFlag(int index) {
    switch (index) {
        case 0: return MOUSEEVENTF_LEFTDOWN;
        case 1: return MOUSEEVENTF_RIGHTDOWN;
        default: return MOUSEEVENTF_MIDDLEDOWN;
    }
}

DWORD ButtonUpFlag(int index) {
    switch (index) {
        case 0: return MOUSEEVENTF_LEFTUP;
        case 1: return MOUSEEVENTF_RIGHTUP;
        default: return MOUSEEVENTF_MIDDLEUP;
    }
}

bool Send(const INPUT& in) {
    if (t_sink) return (*t_sink)(in);
    UINT sent = SendInput(1, const_cast<INPUT*>(&in), sizeof(INPUT));
    if (sent != 1) {
        log::Warn("input: SendInput failed: {}", WinErrorUtf8(GetLastError()));
        return false;
    }
    return true;
}

INPUT MakeKey(WORD vk, WORD scan, DWORD flags) {
    INPUT in{};
    in.type = INPUT_KEYBOARD;
    in.ki.wVk = vk;
    in.ki.wScan = scan;
    in.ki.dwFlags = flags;
    return in;
}

bool SendKeyRaw(const KeyName& key, bool up) {
    WORD scan = static_cast<WORD>(MapVirtualKeyW(key.vk, MAPVK_VK_TO_VSC));
    DWORD flags = 0;
    if (key.extended || IsExtendedKey(key.vk)) flags |= KEYEVENTF_EXTENDEDKEY;
    if (up) flags |= KEYEVENTF_KEYUP;
    return Send(MakeKey(key.vk, scan, flags));
}

bool SendMouse(DWORD flags, int dx = 0, int dy = 0, DWORD data = 0) {
    INPUT in{};
    in.type = INPUT_MOUSE;
    in.mi.dx = dx;
    in.mi.dy = dy;
    in.mi.mouseData = data;
    in.mi.dwFlags = flags;
    return Send(in);
}

void NormalizeAbsolute(int x, int y, int& nx, int& ny) {
    int sw = GetSystemMetrics(SM_CXSCREEN);
    int sh = GetSystemMetrics(SM_CYSCREEN);
    if (sw <= 1) sw = 1920;
    if (sh <= 1) sh = 1080;
    x = std::clamp(x, 0, sw - 1);
    y = std::clamp(y, 0, sh - 1);
    nx = static_cast<int>(static_cast<long long>(x) * 65535 / (sw - 1));
    ny = static_cast<int>(static_cast<long long>(y) * 65535 / (sh - 1));
}

auto FindHeld(const KeyName& key) {
    return std::find_if(g_heldKeys.begin(), g_heldKeys.end(), [&](const KeyName& h) {
        return h.vk == key.vk && h.extended == key.extended;
    });
}

bool ReleaseAutoShift() {
    if (!g_autoShift || std::any_of(g_heldKeys.begin(), g_heldKeys.end(), [](const KeyName& k) { return k.shift; }))
        return true;
    const auto it = FindHeld({VK_SHIFT});
    if (it != g_heldKeys.end()) {
        if (!SendKeyRaw(*it, true)) return false;
        g_heldKeys.erase(it);
    }
    g_autoShift = false;
    return true;
}

}  // namespace

void WithTestSink(const std::function<bool(const INPUT&)>& sink, const std::function<void()>& run) {
    const auto previous = t_sink;
    ScopeExit reset([&] { t_sink = previous; });
    t_sink = &sink;
    run();
}

std::optional<KeyName> ResolveKey(const std::string& name) {
    std::string n = Lower(Trim(name));
    if (n.empty()) return std::nullopt;

    static const std::vector<std::pair<const char*, int>> named = {
        {"backspace", static_cast<WORD>(VK_BACK)},   {"back", static_cast<WORD>(VK_BACK)},        {"tab", static_cast<WORD>(VK_TAB)},
        {"enter", static_cast<WORD>(VK_RETURN)},     {"return", static_cast<WORD>(VK_RETURN)},    {"shift", static_cast<WORD>(VK_SHIFT)},
        {"lshift", static_cast<WORD>(VK_LSHIFT)},    {"rshift", static_cast<WORD>(VK_RSHIFT)},    {"ctrl", static_cast<WORD>(VK_CONTROL)},
        {"control", static_cast<WORD>(VK_CONTROL)},  {"lctrl", static_cast<WORD>(VK_LCONTROL)},   {"rctrl", static_cast<WORD>(VK_RCONTROL)},
        {"alt", static_cast<WORD>(VK_MENU)},         {"lalt", static_cast<WORD>(VK_LMENU)},       {"ralt", static_cast<WORD>(VK_RMENU)},
        {"altgr", VK_RMENU},      {"pause", VK_PAUSE},      {"capslock", VK_CAPITAL},
        {"caps", VK_CAPITAL},     {"esc", VK_ESCAPE},       {"escape", VK_ESCAPE},
        {"space", VK_SPACE},      {"pageup", VK_PRIOR},     {"pgup", VK_PRIOR},
        {"pagedown", VK_NEXT},    {"pgdn", VK_NEXT},        {"end", VK_END},
        {"home", VK_HOME},        {"left", VK_LEFT},        {"up", VK_UP},
        {"right", VK_RIGHT},      {"down", VK_DOWN},        {"printscreen", VK_SNAPSHOT},
        {"prtsc", VK_SNAPSHOT},   {"insert", VK_INSERT},    {"ins", VK_INSERT},
        {"delete", VK_DELETE},    {"del", VK_DELETE},       {"win", VK_LWIN},
        {"lwin", VK_LWIN},        {"rwin", VK_RWIN},        {"meta", VK_LWIN},
        {"cmd", VK_LWIN},         {"super", VK_LWIN},       {"apps", VK_APPS},
        {"menu", VK_APPS},        {"sleep", VK_SLEEP},      {"numlock", VK_NUMLOCK},
        {"scrolllock", VK_SCROLL}, {"multiply", VK_MULTIPLY}, {"add", VK_ADD},
        {"subtract", VK_SUBTRACT}, {"decimal", VK_DECIMAL}, {"divide", VK_DIVIDE},
        {"plus", VK_OEM_PLUS},    {"minus", VK_OEM_MINUS},  {"comma", VK_OEM_COMMA},
        {"period", VK_OEM_PERIOD}, {"slash", VK_OEM_2},     {"backslash", VK_OEM_5},
        {"semicolon", VK_OEM_1},  {"quote", VK_OEM_7},      {"grave", VK_OEM_3},
        {"bracketleft", VK_OEM_4}, {"bracketright", VK_OEM_6},
        {"browserback", VK_BROWSER_BACK}, {"browserforward", VK_BROWSER_FORWARD},
        {"volumemute", VK_VOLUME_MUTE}, {"volumedown", VK_VOLUME_DOWN}, {"volumeup", VK_VOLUME_UP},
        {"medianext", VK_MEDIA_NEXT_TRACK}, {"mediaprev", VK_MEDIA_PREV_TRACK},
        {"mediastop", VK_MEDIA_STOP}, {"mediaplay", VK_MEDIA_PLAY_PAUSE},
    };
    for (const auto& [key, vk] : named) {
        if (n == key) {
            KeyName k;
            k.vk = static_cast<WORD>(vk);
            k.extended = IsExtendedKey(k.vk);
            return k;
        }
    }
    if (n == "numpadenter" || n == "numenter") return KeyName{VK_RETURN, true};
    if (n.size() == 7 && n.starts_with("numpad") && n[6] >= '0' && n[6] <= '9')
        return KeyName{static_cast<WORD>(VK_NUMPAD0 + n[6] - '0')};
    // Function keys.
    if (n.size() >= 2 && n.size() <= 3 && n[0] == 'f') {
        bool digits = true;
        for (size_t i = 1; i < n.size(); ++i) digits = digits && n[i] >= '0' && n[i] <= '9';
        if (digits) {
            int num = std::atoi(n.c_str() + 1);
            if (num >= 1 && num <= 24) {
                KeyName k;
                k.vk = static_cast<WORD>(VK_F1 + num - 1);
                return k;
            }
        }
    }
    if (n.size() == 1) {
        char c = n[0];
        KeyName k;
        if (c >= 'a' && c <= 'z') {
            k.vk = static_cast<WORD>(std::toupper(static_cast<unsigned char>(c)));
            return k;
        }
        if (c >= '0' && c <= '9') {
            k.vk = static_cast<WORD>(c);
            return k;
        }
        // Punctuation and other characters present on the current keyboard layout.
        SHORT vk = VkKeyScanW(static_cast<wchar_t>(static_cast<unsigned char>(c)));
        if (vk != -1) {
            k.vk = static_cast<WORD>(vk & 0xFF);
            k.shift = (vk & 0x100) != 0;
            k.extended = IsExtendedKey(k.vk);
            return k;
        }
    }
    return std::nullopt;
}

bool ResolveChord(const std::string& chord, std::vector<KeyName>& keys) {
    keys.clear();
    std::string c = Trim(chord);
    if (c.empty() || c.size() > 256) return false;
    size_t start = 0;
    while (start < c.size()) {
        const size_t split = c.find('+', start);
        // A literal plus is valid alone or as the last key in "ctrl++".
        if (split == start && start + 1 == c.size()) {
            keys.push_back(KeyName{VK_OEM_PLUS, false, true});
            return true;
        }
        if (split == start || split == c.size() - 1 || keys.size() >= 16) return false;
        auto key = ResolveKey(c.substr(start, split - start));
        if (!key) return false;
        keys.push_back(*key);
        if (split == std::string::npos) break;
        start = split + 1;
    }
    return !keys.empty();
}

bool MoveTo(int x, int y) {
    int nx = 0, ny = 0;
    NormalizeAbsolute(x, y, nx, ny);
    return SendMouse(MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE, nx, ny);
}

bool MoveBy(int dx, int dy) {
    return SendMouse(MOUSEEVENTF_MOVE, dx, dy);
}

bool Button(const std::string& button, bool down) {
    int index = ButtonIndex(button);
    if (index < 0) return false;
    std::lock_guard lock(g_mu);
    if (!down && !g_heldButtons[static_cast<size_t>(index)]) return true;
    bool ok = SendMouse(down ? ButtonDownFlag(index) : ButtonUpFlag(index));
    if (ok) {
        g_heldButtons[static_cast<size_t>(index)] = down;
    }
    return ok;
}

bool Click(const std::string& button, int count) {
    count = std::clamp(count, 1, 10);
    int index = ButtonIndex(button);
    if (index < 0) return false;
    for (int i = 0; i < count; ++i) {
        if (!Button(button, true)) return false;
        if (!Button(button, false)) return false;
        if (i + 1 < count) Sleep(60);
    }
    return true;
}

bool Drag(int fromX, int fromY, int toX, int toY, const std::string& button, int durationMs) {
    if (!MoveTo(fromX, fromY)) return false;
    Sleep(30);
    if (!Button(button, true)) return false;
    durationMs = std::clamp(durationMs, 50, 10000);
    const int steps = std::clamp(durationMs / 15, 4, 120);
    for (int i = 1; i <= steps; ++i) {
        double t = static_cast<double>(i) / steps;
        if (!MoveTo(static_cast<int>(fromX + (static_cast<double>(toX) - fromX) * t),
                    static_cast<int>(fromY + (static_cast<double>(toY) - fromY) * t))) {
            Button(button, false);
            return false;
        }
        Sleep(static_cast<DWORD>(durationMs / steps));
    }
    return Button(button, false);
}

bool Scroll(int dx, int dy, int amount) {
    if (dx < -20 || dx > 20 || dy < -20 || dy > 20 || amount < 1 || amount > 20) return false;
    // Win32 uses positive vertical deltas for up. Our CLI and MCP use positive dy for down.
    bool ok = true;
    if (dy) ok = SendMouse(MOUSEEVENTF_WHEEL, 0, 0, static_cast<DWORD>(-dy * amount * WHEEL_DELTA));
    if (dx) ok = SendMouse(MOUSEEVENTF_HWHEEL, 0, 0, static_cast<DWORD>(dx * amount * WHEEL_DELTA)) && ok;
    return ok;
}

bool IsHeld(const KeyName& key) {
    std::lock_guard lock(g_mu);
    return FindHeld(key) != g_heldKeys.end();
}

bool KeyDown(const KeyName& key) {
    std::lock_guard lock(g_mu);
    if (FindHeld(key) != g_heldKeys.end()) {
        if (key.vk == VK_SHIFT) g_autoShift = false;
        return true;
    }
    if (key.shift && FindHeld({VK_SHIFT}) == g_heldKeys.end() && FindHeld({VK_LSHIFT}) == g_heldKeys.end() &&
        FindHeld({VK_RSHIFT}) == g_heldKeys.end()) {
        if (!SendKeyRaw({VK_SHIFT}, false)) return false;
        g_heldKeys.push_back({VK_SHIFT});
        g_autoShift = true;
    }
    if (!SendKeyRaw(key, false)) {
        ReleaseAutoShift();
        return false;
    }
    g_heldKeys.push_back(key);
    return true;
}

bool KeyUp(const KeyName& key) {
    std::lock_guard lock(g_mu);
    const auto it = FindHeld(key);
    if (it == g_heldKeys.end()) return ReleaseAutoShift();
    if (!SendKeyRaw(*it, true)) return false;
    if (it->vk == VK_SHIFT) g_autoShift = false;
    g_heldKeys.erase(it);
    return ReleaseAutoShift();
}

bool Press(const KeyName& key) {
    if (IsHeld(key)) return true;
    if (!KeyDown(key)) return false;
    Sleep(15);
    return KeyUp(key);
}

bool PressChord(const std::string& chord, const std::function<bool()>& beforeKey) {
    std::vector<KeyName> keys;
    if (!ResolveChord(chord, keys)) return false;
    std::vector<KeyName> pressed;
    bool ok = true;
    for (const KeyName& k : keys) {
        if (IsHeld(k)) continue;
        if ((beforeKey && !beforeKey()) || !KeyDown(k)) {
            ok = false;
            break;
        }
        pressed.push_back(k);
        Sleep(10);
    }
    Sleep(15);
    for (auto it = pressed.rbegin(); it != pressed.rend(); ++it) ok = KeyUp(*it) && ok;
    return ok;
}

bool TypeText(std::wstring_view text, const std::function<bool()>& beforeChunk) {
    // Keep a surrogate pair in the same SendInput call. Inserting each event
    // separately permits another producer to split a character, even mid-key.
    constexpr size_t kUnits = 64;
    std::array<INPUT, kUnits * 2> batch;
    while (!text.empty()) {
        size_t units = std::min(kUnits, text.size());
        if (units < text.size() && IS_HIGH_SURROGATE(text[units - 1]) && IS_LOW_SURROGATE(text[units])) --units;
        for (size_t i = 0; i < units; ++i) {
            batch[2 * i] = MakeKey(0, text[i], KEYEVENTF_UNICODE);
            batch[2 * i + 1] = MakeKey(0, text[i], KEYEVENTF_UNICODE | KEYEVENTF_KEYUP);
        }
        if (beforeChunk && !beforeChunk()) return false;
        const auto count = static_cast<UINT>(2 * units);
        UINT sent = 0;
        if (t_sink) {
            while (sent < count && (*t_sink)(batch[sent])) ++sent;
        } else {
            sent = SendInput(count, batch.data(), sizeof(INPUT));
        }
        if (sent != count) {
            // Never replay an accepted prefix. Retry only the missing key-up.
            if (sent < count && (sent & 1u)) Send(batch[sent]);
            return false;
        }
        text.remove_prefix(units);
    }
    return true;
}

void ReleaseAll() {
    std::lock_guard lock(g_mu);
    for (int i = 2; i >= 0; --i) {
        auto& held = g_heldButtons[static_cast<size_t>(i)];
        if (held && SendMouse(ButtonUpFlag(i))) held = false;
    }
    for (size_t i = g_heldKeys.size(); i > 0; --i) {
        const auto& key = g_heldKeys[i - 1];
        if (!SendKeyRaw(key, true)) continue;
        if (key.vk == VK_SHIFT) g_autoShift = false;
        g_heldKeys.erase(g_heldKeys.begin() + static_cast<ptrdiff_t>(i - 1));
    }
}

Json HeldState() {
    std::lock_guard lock(g_mu);
    Json j = Json::object();
    Json keys = Json::array();
    for (const auto& key : g_heldKeys) keys.push(static_cast<int>(key.vk));
    j["keys"] = std::move(keys);
    Json buttons = Json::array();
    if (g_heldButtons[0]) buttons.push("left");
    if (g_heldButtons[1]) buttons.push("right");
    if (g_heldButtons[2]) buttons.push("middle");
    j["buttons"] = std::move(buttons);
    return j;
}

}  // namespace astra::input
