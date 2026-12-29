#include "seat/seathost.h"

#include "core/i18n.h"
#include "core/json.h"
#include "core/log.h"
#include "core/pipe.h"
#include "core/process.h"
#include "core/wts.h"
#include "seat/capture.h"
#include "seat/pixels.h"
#include "seat/desktop.h"
#include "seat/display.h"
#include "seat/input.h"
#include "seat/launcher.h"

#include "seat/jobs.h"

namespace astra::seat {

namespace {

std::string ArgKey(const Json& req, const char* key, const std::string& fallback = {}) {
    const Json* v = req.find(key);
    return v && v->isString() ? v->asString() : fallback;
}

bool ArgBool(const Json& req, const char* key, bool fallback = false) { return req.boolVal(key, fallback); }

int ArgInt(const Json& req, const char* key, int fallback = 0) { return static_cast<int>(req.intVal(key, fallback)); }

std::vector<std::string> StringList(const Json* arr) {
    std::vector<std::string> out;
    if (!arr || !arr->isArray()) return out;
    for (const Json& item : arr->asArray()) {
        if (item.isString()) out.push_back(item.asString());
        else if (item.isInt()) out.push_back(std::to_string(item.asInt()));
    }
    return out;
}

// ---------------------------------------------------------------- async exec jobs

ExecJobs g_jobs;

std::string DefaultShotPath(const std::string& ext) {
    std::wstring dir = Paths::StateDir() + L"\\shots";
    EnsureDir(dir);
    SYSTEMTIME st{};
    GetLocalTime(&st);
    std::string name = std::format("shot-{:04d}{:02d}{:02d}-{:02d}{:02d}{:02d}-{:03d}.{}", st.wYear, st.wMonth, st.wDay,
                                   st.wHour, st.wMinute, st.wSecond, st.wMilliseconds, ext);
    return WideToUtf8(dir + L"\\" + Utf8ToWide(name));
}

std::wstring ResolveCwd(const Json& req) {
    std::string cwd = ArgKey(req, "cwd");
    if (cwd.empty()) return GetEnvW(L"USERPROFILE");
    return ExpandEnv(Utf8ToWide(cwd));
}

Json HandleScreenshot(const Json& req, const std::function<bool()>& active) {
    capture::Options options;
    std::string path = ArgKey(req, "path");
    std::string format = Lower(ArgKey(req, "format"));
    if (format.empty() && !path.empty()) {
        std::string lower = Lower(path);
        if (lower.size() >= 5 && lower.substr(lower.size() - 5) == ".jpeg") format = "jpeg";
        else if (lower.size() >= 4 && lower.substr(lower.size() - 4) == ".jpg") format = "jpeg";
        else if (lower.size() >= 4 && lower.substr(lower.size() - 4) == ".bmp") format = "bmp";
        else format = "png";
    }
    if (format.empty()) format = "png";
    options.format = format;
    const auto integer = [](const Json& obj, const char* key, int min, int max) {
        const auto* val = obj.find(key);
        return val && val->isInt() && val->asInt() >= min && val->asInt() <= max;
    };
    if (req.contains("quality") && !integer(req, "quality", 1, 100))
        return MakeError(i18n::Fmt("err.badArg", "quality"), "bad_arg");
    if (req.contains("maxWidth") && !integer(req, "maxWidth", 0, 16384))
        return MakeError(i18n::Fmt("err.badArg", "maxWidth"), "bad_arg");
    if (auto* region = req.find("region")) {
        if (!integer(*region, "x", 0, 16383) || !integer(*region, "y", 0, 16383) ||
            !integer(*region, "width", 1, 16384) || !integer(*region, "height", 1, 16384))
            return MakeError(i18n::Fmt("err.badArg", "region"), "bad_arg");
        options.region = capture::Region{ArgInt(*region, "x"), ArgInt(*region, "y"),
                                         ArgInt(*region, "width"), ArgInt(*region, "height")};
    }
    options.quality = ArgInt(req, "quality", 90);
    options.maxWidth = ArgInt(req, "maxWidth");
    options.cursor = ArgBool(req, "cursor", true);
    options.allowGdi = ArgBool(req, "allowGdi", true);
    const bool inlineData = ArgBool(req, "inline", false);
    const bool saveFile = !path.empty() || !inlineData;
    if (req.contains("ifFrame")) {
        options.ifFrame = req.str("ifFrame");
        if (saveFile || options.ifFrame.empty() || options.ifFrame.size() > 128)
            return MakeError(i18n::Fmt("err.badArg", "ifFrame"), "bad_arg");
    }
    if (req.contains("waitMs") && (!integer(req, "waitMs", 0, 10000) ||
                                  (req.intVal("waitMs") > 0 && options.ifFrame.empty())))
        return MakeError(i18n::Fmt("err.badArg", "waitMs"), "bad_arg");
    const auto waitMs = ArgInt(req, "waitMs");
    const auto r = capture::ReadUntilChange(waitMs, [&](uint32_t eventWaitMs) {
        return capture::CaptureScreen(options, eventWaitMs);
    }, active);
    if (r.interrupted) return MakeError(i18n::Tr("err.seatInactive"), "seat_desktop_inactive");
    if (!r.ok) return MakeError(i18n::Fmt("err.screenshot", r.error), "capture_failed");

    Json result = Json::object();
    result["width"] = r.width;
    result["height"] = r.height;
    result["format"] = r.format;
    result["method"] = r.method;
    result["screenWidth"] = r.screenWidth;
    result["screenHeight"] = r.screenHeight;
    result["region"] = Json{{"x", r.source.x}, {"y", r.source.y},
                            {"width", r.source.width}, {"height", r.source.height}};
    result["unchanged"] = r.unchanged;
    result["baselineMatched"] = r.baselineMatched;
    result["samples"] = r.samples;
    result["elapsedMs"] = r.elapsedMs;
    result["timedOut"] = waitMs > 0 && r.unchanged;
    if (!r.frameId.empty()) result["frameId"] = r.frameId;
    result["bytes"] = static_cast<int64_t>(r.bytes.size());
    if (r.unchanged) return MakeOk(std::move(result));
    // Reserve space for base64 expansion and the envelope within the 32 MiB pipe frame.
    if (inlineData && r.bytes.size() > 23u * 1024 * 1024)
        return MakeError("image too large for inline data, use maxWidth, a region or a file", "image_too_large");
    if (saveFile) {
        if (path.empty()) path = DefaultShotPath(r.format == "jpeg" ? "jpg" : r.format);
        std::filesystem::path p(Utf8ToWide(path));
        std::error_code ec;
        if (p.has_parent_path()) std::filesystem::create_directories(p.parent_path(), ec);
        if (!WriteFileBytes(p.wstring(), r.bytes.data(), r.bytes.size()))
            return MakeError(i18n::Fmt("err.screenshot", "could not write the file"), "capture_failed");
        result["path"] = WideToUtf8(p.wstring());
    }
    if (inlineData) {
        result["data"] = Base64Encode(r.bytes.data(), r.bytes.size());
        result["mime"] = r.format == "jpeg" ? "image/jpeg" : r.format == "bmp" ? "image/bmp" : "image/png";
    }
    return MakeOk(std::move(result));
}

Json HandleInput(const std::string& op, const Json& req) {
    if (req.contains("x") != req.contains("y")) return MakeError(i18n::Fmt("err.badArg", "x, y"), "bad_arg");
    for (auto key : {"x", "y", "fromX", "fromY", "toX", "toY", "dx", "dy"}) {
        const auto* value = req.find(key);
        if (!value) continue;
        const int bound = (key[0] == 'd') ? 20 : 32768;
        if (!value->isInt() || value->asInt() < -bound || value->asInt() > bound)
            return MakeError(i18n::Fmt("err.badArg", key), "bad_arg");
    }
    auto button = ArgKey(req, "button", "left");
    if (op == "input.move") {
        bool relative = ArgBool(req, "relative", false);
        int x = ArgInt(req, "x", 0), y = ArgInt(req, "y", 0);
        bool ok = relative ? input::MoveBy(x, y) : input::MoveTo(x, y);
        if (!ok) return MakeError("move failed", "input_failed");
        return MakeOk();
    }
    if (op == "input.click") {
        if (req.contains("x") || req.contains("y")) {
            if (!input::MoveTo(ArgInt(req, "x", 0), ArgInt(req, "y", 0))) return MakeError("move failed", "input_failed");
        }
        int count = std::clamp(ArgInt(req, "count", 1), 1, 10);
        std::vector<std::string> mods = StringList(req.find("modifiers"));
        std::vector<input::KeyName> pressed;
        ScopeExit release([&] {
            for (auto it = pressed.rbegin(); it != pressed.rend(); ++it) input::KeyUp(*it);
        });
        for (const auto& m : mods) {
            auto k = input::ResolveKey(m);
            if (!k) return MakeError(i18n::Fmt("err.badKey", m), "bad_arg");
            if (input::IsHeld(*k)) continue;
            if (!input::KeyDown(*k)) return MakeError("modifier failed", "input_failed");
            pressed.push_back(*k);
        }
        if (!input::Click(button, count)) return MakeError("click failed", "input_failed");
        return MakeOk();
    }
    if (op == "input.down" || op == "input.up") {
        if (req.contains("x")) {
            if (!input::MoveTo(ArgInt(req, "x", 0), ArgInt(req, "y", 0))) return MakeError("move failed", "input_failed");
        }
        if (!input::Button(button, op == "input.down")) return MakeError("button failed", "input_failed");
        return MakeOk();
    }
    if (op == "input.drag") {
        int fromX = ArgInt(req, "fromX", 0), fromY = ArgInt(req, "fromY", 0);
        int toX = ArgInt(req, "toX", 0), toY = ArgInt(req, "toY", 0);
        if (const Json* from = req.find("from"); from && from->isObject()) {
            fromX = static_cast<int>(from->intVal("x", fromX));
            fromY = static_cast<int>(from->intVal("y", fromY));
        }
        if (const Json* to = req.find("to"); to && to->isObject()) {
            toX = static_cast<int>(to->intVal("x", toX));
            toY = static_cast<int>(to->intVal("y", toY));
        }
        int duration = std::clamp(ArgInt(req, "durationMs", 400), 50, 10000);
        if (!input::Drag(fromX, fromY, toX, toY, button, duration)) return MakeError("drag failed", "input_failed");
        return MakeOk();
    }
    if (op == "input.scroll") {
        if (req.contains("x") || req.contains("y")) {
            if (!input::MoveTo(ArgInt(req, "x", 0), ArgInt(req, "y", 0))) return MakeError("move failed", "input_failed");
        }
        int dx = ArgInt(req, "dx", 0), dy = ArgInt(req, "dy", 0);
        int amount = std::clamp(ArgInt(req, "amount", 1), 1, 20);
        if (!req.contains("dx") && !req.contains("dy")) dy = 1;
        if (!input::Scroll(dx, dy, amount)) return MakeError("scroll failed", "input_failed");
        return MakeOk();
    }
    if (op == "input.key") {
        std::string chord = ArgKey(req, "chord");
        std::string keyName = ArgKey(req, "key");
        if (chord.empty() && keyName.empty()) return MakeError(i18n::Fmt("err.badArg", "key"), "bad_arg");
        std::vector<std::string> mods = StringList(req.find("modifiers"));
        std::string full;
        for (const auto& m : mods) full += m + "+";
        full += chord.empty() ? keyName : chord;
        int count = std::clamp(ArgInt(req, "count", 1), 1, 10);
        for (int i = 0; i < count; ++i) {
            if (!input::PressChord(full)) return MakeError(i18n::Fmt("err.badKey", full), "bad_arg");
            if (i + 1 < count) Sleep(40);
        }
        return MakeOk();
    }
    if (op == "input.keydown" || op == "input.keyup") {
        std::string keyName = ArgKey(req, "key");
        auto key = input::ResolveKey(keyName);
        if (!key) return MakeError(i18n::Fmt("err.badKey", keyName), "bad_arg");
        bool ok = op == "input.keydown" ? input::KeyDown(*key) : input::KeyUp(*key);
        if (!ok) return MakeError("key input failed", "input_failed");
        return MakeOk();
    }
    if (op == "input.text") {
        std::string text = ArgKey(req, "text");
        if (text.empty()) return MakeOk();
        if (!input::TypeText(Utf8ToWide(text))) return MakeError("text input failed", "input_failed");
        return MakeOk();
    }
    if (op == "input.release") {
        input::ReleaseAll();
        capture::ReleaseCache();
        const Json state = input::HeldState();
        if (!state.find("keys")->empty() || !state.find("buttons")->empty())
            return MakeError("could not release all held input", "input_failed", state);
        return MakeOk(state);
    }
    return MakeError("unknown input op", "unknown_op");
}

Json HandleDesktop(const std::string& op, const Json& req) {
    if (op == "desktop.windows") {
        const auto* id = req.find("pid");
        if ((id && (!id->isInt() || id->asInt() < 1 || id->asInt() > MAXDWORD)) ||
            (req.contains("title") && !req.find("title")->isString()))
            return MakeError("invalid window filter", "bad_arg");
        auto windows = desktop::ListWindows(!ArgBool(req, "all", false), static_cast<DWORD>(req.intVal("pid")),
                                            req.str("title"));
        Json arr = Json::array();
        for (const auto& w : windows) arr.push(desktop::ToJson(w));
        Json result = Json::object();
        result["windows"] = std::move(arr);
        result["count"] = static_cast<int64_t>(windows.size());
        return MakeOk(std::move(result));
    }
    if (op == "desktop.elements") {
        for (const auto key : {"pid", "hwnd", "maxNodes", "maxDepth"}) {
            const auto* value = req.find(key);
            if (value && !value->isInt()) return MakeError(i18n::Fmt("err.badArg", key), "bad_arg");
        }
        const auto count = req.intVal("maxNodes", 80), depth = req.intVal("maxDepth", 5);
        if (count < 1 || count > 300 || depth < 0 || depth > 10) return MakeError("invalid tree limits", "bad_arg");
        HWND hwnd = GetForegroundWindow();
        DWORD pid = 0;
        if (!hwnd || !GetWindowThreadProcessId(hwnd, &pid)) return MakeError("no foreground window", "not_found");
        if ((req.contains("pid") && req.intVal("pid") != pid) ||
            (req.contains("hwnd") && req.intVal("hwnd") != reinterpret_cast<intptr_t>(hwnd)))
            return MakeError("foreground window changed", "target_changed");
        const auto* details = req.find("includeActions");
        if (details && !details->isBool()) return MakeError("invalid includeActions", "bad_arg");
        return desktop::InspectElements(hwnd, static_cast<int>(count), static_cast<int>(depth), true,
                                        req.boolVal("includeActions"));
    }
    if (op == "desktop.observe") {
        bool windows = ArgBool(req, "windows", true);
        int maxWindows = std::clamp(ArgInt(req, "maxWindows", 100), 1, 500);
        return MakeOk(desktop::Observe(windows, maxWindows));
    }
    if (op == "desktop.wait") {
        std::string title = ArgKey(req, "title");
        DWORD pid = static_cast<DWORD>(req.intVal("pid", 0));
        const int timeoutMs = TimeoutsFor(req).workMs;
        auto found = desktop::WaitForWindow(title, pid, timeoutMs);
        if (!found) return MakeError(i18n::Fmt("err.windowNotFound", title.empty() ? std::to_string(pid) : title), "not_found");
        return MakeOk(desktop::ToJson(*found));
    }
    return MakeError("unknown desktop op", "unknown_op");
}

class SeatHost {
public:
    SeatHost(std::string channel, PipePeer daemon, UniqueHandle process)
        : channel_(std::move(channel)), daemon_(daemon), process_(std::move(process)) {}

    bool Start(std::string* error) {
        return server_.Start(Paths::SeatPipe(channel_), [this](const Json& req, PipePeer caller) {
            const auto op = req.str("op");
            // Keep each multi-event gesture atomic relative to other requests and lease cleanup.
            std::unique_lock sequence(inputMu_, std::defer_lock);
            if (op.starts_with("input.") || op == "desktop.focus" || op == "desktop.window" || op == "desktop.act") sequence.lock();
            // Discovery must work before the daemon establishes the control pipe.
            if (op != "seat.identity" && op != "ping" && !Authorize(caller))
                return MakeError("request must come from the seat's daemon", "wrong_peer");
            if (sequence.owns_lock()) ReleasePendingInput();
            return Handle(req);
        }, error);
    }
    void WaitForStop() {
        while (WaitForSingleObject(stopEvent_, 1000) == WAIT_TIMEOUT) {
            {
                std::lock_guard lock(ownerMu_);
                CheckOwner();
            }
            capture::ReleaseCache(true);
            if (releasePending_) {
                std::lock_guard lock(inputMu_);
                ReleasePendingInput();
            }
        }
    }
    void Stop() { server_.Stop(); }
    void RequestStop() {
        stop_ = true;
        if (stopEvent_) SetEvent(stopEvent_);
    }
    void SetStopEvent(HANDLE ev) { stopEvent_ = ev; }
    HANDLE StopEvent() const { return stopEvent_; }
    void ShutdownJobs() { g_jobs.CancelAll(); }

    Json Handle(const Json& req) {
        const std::string op = req.str("op");
        try {
            if (op == "ping") {
                Json r = Json::object();
                r["pong"] = true;
                r["pid"] = static_cast<int64_t>(GetCurrentProcessId());
                return MakeOk(std::move(r));
            }
            if (op == "shutdown") {
                RequestStop();
                Json r = Json::object();
                r["stopping"] = true;
                return MakeOk(std::move(r));
            }
            if (op == "seat.identity") {
                Json r = Json::object();
                r["pid"] = static_cast<int64_t>(GetCurrentProcessId());
                r["sessionId"] = static_cast<int64_t>(wts::CurrentSessionId());
                r["user"] = WideToUtf8(proc::CurrentUserName());
                r["channel"] = channel_;
                r["version"] = kVersionA;
                r["stateDir"] = WideToUtf8(Paths::StateDir());
                return MakeOk(std::move(r));
            }
            if (op == "seat.display" || op == "display.get") {
                auto measured = display::ToJson(display::Measure());
                if (req.boolVal("includeAccess")) {
                    const auto active = wts::CurrentDesktopReceivesInput();
                    const auto locked = wts::SessionLocked(wts::CurrentSessionId());
                    if (active) measured["inputDesktopActive"] = *active;
                    if (locked) measured["seatLocked"] = *locked;
                }
                return MakeOk(std::move(measured));
            }
            if (op == "display.set") {
                std::string err;
                if (!display::Apply(ArgInt(req, "width", 0), ArgInt(req, "height", 0), ArgInt(req, "scale", 100), &err))
                    return MakeError(i18n::Fmt("err.displayNotApplied", err), "display_not_applied");
                return MakeOk(display::ToJson(display::Measure()));
            }
            if (op == "seat.status") {
                Json r = Json::object();
                r["pid"] = static_cast<int64_t>(GetCurrentProcessId());
                r["sessionId"] = static_cast<int64_t>(wts::CurrentSessionId());
                r["display"] = display::ToJson(display::Measure());
                r["apps"] = launcher::Status();
                r["held"] = input::HeldState();
                r["jobs"] = g_jobs.List();
                return MakeOk(std::move(r));
            }
            // A host Win+L is unrelated to the child input desktop. Refuse
            // interactive requests only when the seat's own desktop is unavailable.
            // Diagnostics, background jobs, UIA queries and cleanup stay available.
            const auto interactive = [this] {
                return !stop_ && !releasePending_ && wts::CurrentDesktopReceivesInput().value_or(false);
            };
            const bool needsInputDesktop = (op.starts_with("input.") && op != "input.release") ||
                op == "desktop.focus" || op == "desktop.window" || op == "desktop.act" || op == "screenshot" ||
                op == "pixels" || op == "desktop.inspect" || op == "seat.probe";
            if (needsInputDesktop &&
                (!interactive() || wts::SessionLocked(wts::CurrentSessionId()).value_or(false)))
                return MakeError(i18n::Tr("err.seatInactive"), "seat_desktop_inactive");
            if (op == "seat.probe") {
                Json probe = capture::ProbeReadback(interactive);
                probe["hostPid"] = GetCurrentProcessId();
                probe["sessionId"] = wts::CurrentSessionId();
                return MakeOk(std::move(probe));
            }
            if (op == "desktop.window" || op == "desktop.focus")
                return desktop::WindowAction(req, interactive, op == "desktop.focus");
            if (op == "desktop.wait_element" || op == "desktop.act") {
                const bool mutate = op == "desktop.act";
                if (mutate && !interactive()) return MakeError(i18n::Tr("err.seatInactive"), "seat_desktop_inactive");
                return desktop::TargetElement(GetForegroundWindow(), req, mutate, [&, this] {
                    return mutate ? interactive() : !stop_ && !releasePending_;
                });
            }
            if (op == "desktop.inspect")
                return desktop::InspectWindow(GetForegroundWindow(), req, interactive, HandleScreenshot);
            if (op == "screenshot") return HandleScreenshot(req, interactive);
            if (op == "pixels") return capture::ReadPixels(req, interactive);
            if (op == "input.sequence") return input::RunSequence(req, interactive);
            if (op.rfind("input.", 0) == 0) return HandleInput(op, req);
            if (op == "run") {
                std::string command = ArgKey(req, "command");
                if (command.empty()) return MakeError(i18n::Fmt("err.badArg", "command"), "bad_arg");
                const int timeoutMs = TimeoutsFor(req).workMs;
                std::wstring cwd = ResolveCwd(req);
                bool shell = ArgBool(req, "shell", false);
                std::wstring wcmd = Utf8ToWide(command);
                proc::CaptureResult cr;
                if (shell || !req.contains("args")) {
                    cr = shell ? proc::RunShell(wcmd, cwd, static_cast<uint32_t>(timeoutMs))
                               : proc::RunCapture(wcmd, cwd, static_cast<uint32_t>(timeoutMs));
                } else {
                    std::wstring line = proc::QuoteArg(wcmd);
                    for (const auto& a : StringList(req.find("args"))) line += L" " + proc::QuoteArg(Utf8ToWide(a));
                    cr = proc::RunCapture(line, cwd, static_cast<uint32_t>(timeoutMs));
                }
                if (!cr.spawnError.empty()) return MakeError(i18n::Fmt("err.launchFailed", cr.spawnError), "exec_failed");
                Json r = Json::object();
                r["exitCode"] = static_cast<int64_t>(cr.exitCode);
                r["output"] = cr.output;
                r["error"] = cr.error;
                r["timedOut"] = cr.timedOut;
                r["truncated"] = cr.truncated;
                r["elapsedMs"] = static_cast<int64_t>(cr.elapsedMs);
                return MakeOk(std::move(r));
            }
            if (op == "exec.start") {
                std::string command = ArgKey(req, "command");
                if (command.empty()) return MakeError(i18n::Fmt("err.badArg", "command"), "bad_arg");
                std::wstring wcmd = Utf8ToWide(command);
                std::wstring line;
                if (ArgBool(req, "shell", true)) {
                    line = proc::ShellCommand(wcmd);
                } else if (req.contains("args")) {
                    line = proc::QuoteArg(wcmd);
                    for (const auto& a : StringList(req.find("args"))) line += L" " + proc::QuoteArg(Utf8ToWide(a));
                } else {
                    line = wcmd;
                }
                std::string err;
                Json started = g_jobs.Start(line, ResolveCwd(req), &err);
                if (started.isNull() || started.empty()) return MakeError(err, "exec_failed");
                return MakeOk(std::move(started));
            }
            if (op == "exec.read") {
                std::string id = ArgKey(req, "id");
                Json r = g_jobs.Read(id, TimeoutsFor(req).workMs, ArgInt(req, "maxBytes", 65536));
                if (r.isNull() || r.empty()) return MakeError(i18n::Fmt("err.execNotFound", id), "not_found");
                return MakeOk(std::move(r));
            }
            if (op == "exec.cancel") {
                std::string id = ArgKey(req, "id");
                if (!g_jobs.Cancel(id)) return MakeError(i18n::Fmt("err.execNotFound", id), "not_found");
                return MakeOk();
            }
            if (op == "exec.list") {
                Json r = Json::object();
                r["jobs"] = g_jobs.List();
                return MakeOk(std::move(r));
            }
            if (op == "ps.list") {
                auto procs = proc::ListSessionProcesses(wts::CurrentSessionId());
                Json arr = Json::array();
                for (const auto& p : procs) {
                    Json j = Json::object();
                    j["pid"] = static_cast<int64_t>(p.pid);
                    j["name"] = WideToUtf8(p.name);
                    j["workingSetBytes"] = static_cast<int64_t>(p.workingSetBytes);
                    j["user"] = WideToUtf8(p.user);
                    arr.push(std::move(j));
                }
                Json r = Json::object();
                r["processes"] = std::move(arr);
                return MakeOk(std::move(r));
            }
            if (op == "ps.kill") {
                DWORD pid = static_cast<DWORD>(req.intVal("pid", 0));
                if (pid == 0) return MakeError(i18n::Fmt("err.badArg", "pid"), "bad_arg");
                DWORD err = 0;
                if (!proc::KillProcess(pid, &err)) return MakeError(WinErrorUtf8(err), "ps_failed");
                return MakeOk();
            }
            if (op.rfind("desktop.", 0) == 0) return HandleDesktop(op, req);
            if (op == "launch.codex" || op == "launch.cua" || op == "launch.agent") {
                const auto id = op == "launch.agent" ? ArgKey(req, "tool") : op.substr(7);
                if (!launcher::FindAgent(id)) return MakeError(i18n::Fmt("err.badArg", "tool"), "bad_arg");
                std::wstring extra;
                if (op == "launch.cua") {
                    const auto mode = ArgKey(req, "mode", "serve");
                    if (mode != "serve" && mode != "mcp") return MakeError(i18n::Fmt("err.badArg", "mode"), "bad_arg");
                    extra = Utf8ToWide(mode);
                } else {
                    auto line = launcher::BuildArguments(req);
                    if (!line) return MakeError(i18n::Fmt("err.badArg", "args"), "bad_arg");
                    extra = std::move(*line);
                }
                auto lr = launcher::LaunchAgent(id, ResolveCwd(req), extra);
                if (!lr.ok) return MakeError(lr.error, "launch_failed", lr.ToJson());
                return MakeOk(lr.ToJson());
            }
            if (op == "launch.app") {
                std::string path = ArgKey(req, "path");
                if (path.empty()) return MakeError(i18n::Fmt("err.badArg", "path"), "bad_arg");
                auto line = launcher::BuildArguments(req);
                if (!line) return MakeError(i18n::Fmt("err.badArg", "args"), "bad_arg");
                auto lr = launcher::LaunchApp(Utf8ToWide(path), *line, ResolveCwd(req));
                if (!lr.ok) return MakeError(lr.error, "launch_failed", lr.ToJson());
                return MakeOk(lr.ToJson());
            }
            if (op == "apps.status") return MakeOk(launcher::Status());
            return MakeError(i18n::Fmt("err.unknownOp", op), "unknown_op");
        } catch (const std::exception& e) {
            log::Error("seat host: op {} threw: {}", op, e.what());
            return MakeError(std::string("internal error: ") + e.what(), "internal");
        }
    }

private:
    void ReleasePendingInput() {
        if (releasePending_.exchange(false)) {
            input::ReleaseAll();
            capture::ReleaseCache();
        }
    }

    void CheckOwner() {
        if (process_ && WaitForSingleObject(process_.get(), 0) != WAIT_TIMEOUT) {
            process_.Reset();
            releasePending_ = true;
            log::Info("seat host: daemon exited, awaiting reattachment");
        }
    }

    bool Authorize(PipePeer caller) {
        std::lock_guard lock(ownerMu_);
        if (caller.sessionId != daemon_.sessionId) return false;
        CheckOwner();
        if (process_) return caller.pid == daemon_.pid;

        // Keep running jobs after a daemon restart. Only bind to the same
        // executable in the original parent session, serving this channel and
        // explicitly acknowledging our own PID, session, and state directory.
        UniqueHandle process(OpenProcess(SYNCHRONIZE, FALSE, caller.pid));
        if (!process || !caller.SameExecutable()) return false;
        Json hello{{"op", "seat.attach"}, {"sessionId", static_cast<int64_t>(wts::CurrentSessionId())},
                   {"stateDir", WideToUtf8(Paths::StateDir())}};
        if (!IsOk(PipeClient::Call(Paths::ControlPipe(channel_), hello, 2000, caller))) return false;
        process_ = std::move(process);
        daemon_ = caller;
        log::Info("seat host: reattached to daemon {}", caller.pid);
        return true;
    }

    std::string channel_;
    std::mutex ownerMu_;
    std::mutex inputMu_;
    std::atomic<bool> releasePending_{false};
    PipePeer daemon_;
    UniqueHandle process_;
    PipeServer server_;
    HANDLE stopEvent_ = nullptr;
    std::atomic<bool> stop_{false};
};

}  // namespace

int RunSeatHost(const std::string& channel, DWORD daemonPid) {
    // Never run the automation server on the primary desktop, even if this
    // internal command is accidentally invoked from a shell.
    DWORD parentSession = 0;
    const DWORD sid = wts::CurrentSessionId();
    if (!sid || !daemonPid || !ProcessIdToSessionId(daemonPid, &parentSession) || parentSession == sid)
        return 1;
    const PipePeer parent{daemonPid, parentSession};
    UniqueHandle process(OpenProcess(SYNCHRONIZE, FALSE, daemonPid));
    if (!process || !parent.SameExecutable()) return 1;
    Json hello{{"op", "seat.bootstrap"}, {"sessionId", static_cast<int64_t>(sid)},
               {"stateDir", WideToUtf8(Paths::StateDir())}};
    if (!IsOk(PipeClient::Call(Paths::ControlPipe(channel), hello, 5000, {daemonPid, parentSession}))) {
        log::Error("seat host: daemon did not confirm the child session");
        return 1;
    }
    // Single seat host per channel.
    std::wstring mutexName = Paths::SeatSlotMutex(Paths::SanitizeChannel(channel));
    HANDLE slot = CreateMutexW(nullptr, TRUE, mutexName.c_str());
    if (!slot) return 1;
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        log::Warn("seat host: another seat host already holds the slot for channel {}", channel);
        CloseHandle(slot);
        return 0;
    }
    auto closeSlot = ScopeExit([&] {
        if (slot) {
            ReleaseMutex(slot);
            CloseHandle(slot);
        }
    });

    const auto co = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    ScopeExit uninit([&] { if (SUCCEEDED(co)) CoUninitialize(); });

    display::MakeThreadDpiAware();
    HANDLE stopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!stopEvent) return 1;
    SeatHost host(channel, parent, std::move(process));
    host.SetStopEvent(stopEvent);
    std::string err;
    if (!host.Start(&err)) {
        log::Error("seat host: could not start the seat pipe: {}", err);
        CloseHandle(stopEvent);
        return 1;
    }
    log::Info("seat host: serving {} in session {} (pid {})", WideToUtf8(Paths::SeatPipe(channel)),
              wts::CurrentSessionId(), GetCurrentProcessId());

    host.WaitForStop();
    log::Info("seat host: shutting down");
    host.Stop();
    host.ShutdownJobs();
    capture::ReleaseCache();
    input::ReleaseAll();
    CloseHandle(stopEvent);
    return 0;
}

}  // namespace astra::seat
