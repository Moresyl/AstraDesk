#include "seat/input.h"

#include "core/pipe.h"

namespace astra::input {
namespace {

bool Integer(const Json& j, const char* key, int64_t lo, int64_t hi) {
    const Json* n = j.find(key);
    return n && n->isInt() && n->asInt() >= lo && n->asInt() <= hi;
}

bool Only(const Json& action, std::initializer_list<std::string_view> keys) {
    for (const auto& [name, value] : action.asObject()) {
        if (name != "type" && std::find(keys.begin(), keys.end(), name) == keys.end()) return false;
    }
    return true;
}

struct Target {
    int64_t pid;
    int64_t hwnd;

    bool Matches(HWND window) const {
        if (!window || (hwnd && reinterpret_cast<intptr_t>(window) != hwnd)) return false;
        DWORD actual = 0;
        return GetWindowThreadProcessId(window, &actual) != 0 && (!pid || actual == pid);
    }
    bool InFocus() const { return (!pid && !hwnd) || Matches(GetForegroundWindow()); }
    bool Contains(int x, int y) const {
        if (!pid && !hwnd) return true;
        const HWND hit = WindowFromPoint({x, y});
        return hit && Matches(GetAncestor(hit, GA_ROOT));
    }
};

bool OnScreen(int64_t x, int64_t y) {
    return x >= 0 && y >= 0 && x < GetSystemMetrics(SM_CXSCREEN) && y < GetSystemMetrics(SM_CYSCREEN);
}

Json Failure(const char* code, const char* message, size_t index, size_t completed) {
    return MakeError(message, code, Json{{"failedIndex", index}, {"completed", completed}});
}

}  // namespace

Json RunSequence(const Json& req, const std::function<bool()>& desktopActive) {
    for (const auto& [key, value] : req.asObject()) {
        if (key != "op" && key != "agent" && key != "token" && key != "id" && key != "timeoutMs" &&
            key != "actions" && key != "expectedPid" && key != "expectedHwnd")
            return MakeError("unknown sequence field", "bad_arg");
    }
    const auto* list = req.arrayAt("actions");
    if (!list || list->empty() || list->size() > 64)
        return MakeError("expected 1-64 actions", "bad_arg");
    if ((req.contains("expectedPid") && !Integer(req, "expectedPid", 1, MAXDWORD)) ||
        (req.contains("expectedHwnd") && !Integer(req, "expectedHwnd", 1, INT64_MAX)))
        return MakeError("expected a positive foreground PID or HWND", "bad_arg");
    const Target target{req.intVal("expectedPid"), req.intVal("expectedHwnd")};
    const auto& actions = list->asArray();
    size_t units = 0;
    int64_t delay = 0;
    // Validate even the last item before the first Windows event. Reject extra
    // fields on actions so a misspelled target or gesture never silently runs.
    for (size_t i = 0; i < actions.size(); ++i) {
        const auto& a = actions[i];
        const auto type = a.str("type");
        bool valid = false;
        if (type == "click" || type == "move") {
            valid = Integer(a, "x", 0, 16383) && Integer(a, "y", 0, 16383);
            if (type == "click") {
                const auto button = a.str("button");
                valid = valid && Only(a, {"x", "y", "button"}) &&
                        (!a.contains("button") || button == "left" || button == "right" || button == "middle");
            } else valid = valid && Only(a, {"x", "y"});
            if (valid && desktopActive && !OnScreen(a.intVal("x"), a.intVal("y")))
                return Failure("out_of_bounds", "point outside seat display", i, 0);
        } else if (type == "text") {
            const auto* text = a.find("text");
            valid = Only(a, {"text"}) && text && text->isString() && !text->asString().empty() &&
                    text->asString().size() <= 16384 && text->asString().find('\0') == std::string::npos;
            if (valid) units += Utf8ToWide(text->asString()).size();
        } else if (type == "key") {
            std::vector<KeyName> keys;
            valid = Only(a, {"chord"}) && ResolveChord(a.str("chord"), keys) && keys.size() <= 6;
        } else if (type == "scroll") {
            valid = Only(a, {"dx", "dy"}) && (!a.contains("dx") || Integer(a, "dx", -20, 20)) &&
                    (!a.contains("dy") || Integer(a, "dy", -20, 20)) && (a.intVal("dx") || a.intVal("dy"));
        } else if (type == "pause") {
            valid = Only(a, {"ms"}) && Integer(a, "ms", 1, 2000);
            if (valid) delay += a.intVal("ms");
        }
        if (!valid) return Failure("bad_arg", "invalid input action", i, 0);
        if (units > 4096 || delay > 2000)
            return Failure("bad_arg", "sequence exceeds 4096 UTF-16 units or 2000 ms of pauses", i, 0);
    }
    if (!desktopActive) return MakeOk(Json{{"validated", actions.size()}, {"completed", 0}});
    const Json held = HeldState();
    if (!held.find("keys")->empty() || !held.find("buttons")->empty())
        return Failure("input_held", "release held input before a sequence", 0, 0);

    for (size_t i = 0; i < actions.size(); ++i) {
        const Json& a = actions[i];
        const std::string type = a.str("type");
        const char* error = nullptr;
        const auto ready = [&] {
            if (!desktopActive()) error = "seat_desktop_inactive";
            else if (!target.InFocus()) error = "target_changed";
            return !error;
        };
        bool ok = ready();
        if (ok && type == "text") {
            ok = TypeText(Utf8ToWide(a.str("text")), ready);
        } else if (ok && type == "key") {
            ok = PressChord(a.str("chord"), ready);
        } else if (ok && type == "pause") {
            int left = static_cast<int>(a.intVal("ms"));
            while (left > 0 && ok) {
                const auto slice = std::min(left, 50);
                Sleep(static_cast<DWORD>(slice));
                left -= slice;
                ok = ready();
            }
        } else if (ok && type == "scroll") {
            POINT pt{};
            if (!GetCursorPos(&pt) || !target.Contains(pt.x, pt.y)) error = "target_changed";
            ok = !error && Scroll(static_cast<int>(a.intVal("dx")), static_cast<int>(a.intVal("dy")), 1);
        } else if (ok) {
            const int x = static_cast<int>(a.intVal("x"));
            const int y = static_cast<int>(a.intVal("y"));
            if (!OnScreen(x, y) || !target.Contains(x, y)) error = "target_changed";
            ok = !error && MoveTo(x, y);
            if (ok && type == "click") {
                if (!target.Contains(x, y)) error = "target_changed";
                ok = ready() && Click(a.str("button", "left"), 1);
            }
        }
        if (!ok) {
            // No input was held at entry. Release only this sequence's state.
            ReleaseAll();
            return Failure(error ? error : "input_failed", "input sequence interrupted", i, i);
        }
    }
    return MakeOk(Json{{"completed", actions.size()}});
}

}  // namespace astra::input
