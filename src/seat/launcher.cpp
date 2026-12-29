#include "seat/launcher.h"

#include "core/i18n.h"
#include "core/log.h"
#include "core/process.h"
#include "core/wts.h"

#include <shellapi.h>

namespace astra::launcher {

namespace {

std::vector<std::wstring> AgentDirs() {
    std::vector<std::wstring> dirs;
    auto add = [&](const wchar_t* key, const wchar_t* suffix) {
        const auto base = GetEnvW(key);
        if (!base.empty() && DirExists(base + suffix)) dirs.push_back(base + suffix);
    };
    add(L"APPDATA", L"\\npm");
    add(L"USERPROFILE", L"\\.local\\bin");
    add(L"USERPROFILE", L"\\.cargo\\bin");
    add(L"USERPROFILE", L"\\.dotnet\\tools");
    add(L"LOCALAPPDATA", L"\\Programs\\Cua\\cua-driver\\bin");
    return dirs;
}

// Tracking a process handle avoids PID reuse and avoids reading command lines
// of unrelated node.exe or cmd.exe processes in this session.
struct TrackedProcess {
    UniqueHandle process;
    DWORD pid = 0;
    DWORD Running() {
        if (process && WaitForSingleObject(process.get(), 0) == WAIT_TIMEOUT) return pid;
        process.Reset();
        return 0;
    }
};
std::mutex launchMutex;
TrackedProcess trackedAgents[std::size(kAgents)];

DWORD FindRunning(const std::vector<proc::ProcessInfo>& processes, const std::wstring& name, TrackedProcess& tracked) {
    for (const auto& p : processes) {
        if (Lower(p.name) == name) return p.pid;
    }
    return tracked.Running();
}

LaunchResult LaunchTool(const AgentSpec& tool, const std::wstring& cwd, const std::wstring& args) {
    std::lock_guard lock(launchMutex);
    LaunchResult result;
    result.name = WideToUtf8(tool.executable);
    auto& tracked = trackedAgents[&tool - kAgents];
    const DWORD session = wts::CurrentSessionId();
    result.pid = FindRunning(proc::ListProcesses(session), std::wstring(tool.executable) + L".exe", tracked);
    if (result.pid) {
        result.ok = result.already = true;
        return result;
    }
    auto path = proc::ResolveExecutable(tool.executable, AgentDirs());
    if (path.empty()) {
        result.error = i18n::Fmt("launch.agentMissing", result.name);
        return result;
    }
    const auto work = ExpandEnv(cwd.empty() ? L"%USERPROFILE%" : cwd);
    if (!DirExists(work)) {
        result.error = WinErrorUtf8(ERROR_DIRECTORY);
        return result;
    }
    auto cmd = PrepareCommand(path, args, &result.error);
    if (cmd.executable.empty()) return result;
    DWORD err = 0;
    // A new WT window never targets an existing tab in another session. WT
    // treats semicolons as command separators, so use a console for those.
    if (cmd.useTerminal && work.find(L';') == std::wstring::npos) {
        const auto wt = FindTerminal();
        if (!wt.empty()) {
            auto title = Utf8ToWide(i18n::Fmt("launch.agentTitle", tool.label));
            auto line = L"-w new new-tab --title " + proc::QuoteArg(title) + L" -d " + proc::QuoteArg(work) +
                        L" " + proc::QuoteArg(cmd.executable);
            if (!cmd.arguments.empty()) line += L" " + cmd.arguments;
            result.pid = proc::LaunchDetached(wt, line, work, &err, false);
            if (!result.pid) log::Warn("launcher: terminal unavailable ({})", WinErrorUtf8(err));
        }
    }
    if (!result.pid) {
        result.pid = proc::LaunchDetached(cmd.executable, cmd.arguments, work, &err, false, &tracked.process);
    }
    result.ok = result.pid != 0;
    tracked.pid = result.pid;
    if (!result.ok) result.error = WinErrorUtf8(err);
    else log::Info("launcher: {} started in session {} (pid {})", result.name, session, result.pid);
    return result;
}

}  // namespace

std::optional<std::wstring> BuildArguments(const Json& request) {
    std::wstring line;
    if (const auto* list = request.find("argv")) {
        if (!list->isArray() || list->size() > 256 || request.contains("args")) return std::nullopt;
        for (const auto& arg : list->asArray()) {
            if (!arg.isString() || arg.asString().find('\0') != std::string::npos) return std::nullopt;
            if (!line.empty()) line += L' ';
            line += proc::QuoteArg(Utf8ToWide(arg.asString()));
            if (line.size() > 30000) return std::nullopt;
        }
    } else if (const auto* raw = request.find("args")) {
        if (!raw->isString()) return std::nullopt;
        line = Utf8ToWide(raw->asString());
        if (line.size() > 30000 || line.find(L'\0') != std::wstring::npos) return std::nullopt;
    }
    return line;
}

Command PrepareCommand(const std::wstring& path, const std::wstring& args, std::string* error) {
    const std::filesystem::path file(path);
    const auto ext = Lower(file.extension().native());
    if (ext != L".cmd" && ext != L".bat") {
        return {path, args, path.find(L';') == std::wstring::npos && args.find(L';') == std::wstring::npos};
    }
    const auto stem = Lower(file.stem().native());
    const wchar_t* module = nullptr;
    if (stem == L"codex") module = L"node_modules\\@openai\\codex\\bin\\codex.js";
    if (stem == L"claude") module = L"node_modules\\@anthropic-ai\\claude-code\\cli.js";
    if (stem == L"gemini") module = L"node_modules\\@google\\gemini-cli\\dist\\index.js";
    if (module) {
        const auto dir = file.parent_path();
        const auto cli = dir / module;
        if (FileExists(cli.native())) {
            auto node = (dir / L"node.exe").wstring();
            if (!FileExists(node)) node = proc::ResolveExecutable(L"node.exe");
            if (!node.empty()) {
                auto line = proc::QuoteArg(cli.native());
                if (!args.empty()) line += L" " + args;
                return {node, line, false};
            }
        }
    }

    // cmd /s strips precisely the outer pair. Quote each argument separately.
    // Reject embedded quotes, line breaks and expansion syntax in batch input.
    auto invalid = [error]() {
        if (error) *error = WinErrorUtf8(ERROR_INVALID_PARAMETER);
        return Command{};
    };
    if (path.find_first_of(L"\"%\r\n") != std::wstring::npos) return invalid();
    auto shell = GetEnvW(L"ComSpec");
    if (shell.empty()) shell = proc::ResolveExecutable(L"cmd.exe");
    if (shell.empty()) return invalid();
    std::wstring line = L"/d /v:off /s /c \"\"" + path + L"\"";
    if (!args.empty()) {
        int count = 0;
        LPWSTR* argv = CommandLineToArgvW((L"app " + args).c_str(), &count);
        if (!argv) return invalid();
        ScopeExit freeArgs([argv] { LocalFree(argv); });
        for (int i = 1; i < count; ++i) {
            if (std::wstring_view(argv[i]).find_first_of(L"\"%\r\n") != std::wstring::npos) return invalid();
            line += L" \"" + std::wstring(argv[i]) + L"\"";
        }
    }
    return {shell, line + L"\"", false};
}

Json LaunchResult::ToJson() const {
    Json j = Json::object();
    j["ok"] = ok;
    j["already"] = already;
    j["pid"] = static_cast<int64_t>(pid);
    j["name"] = name;
    if (!error.empty()) j["error"] = error;
    return j;
}

std::wstring FindTerminal() {
    std::vector<std::wstring> extra;
    std::wstring local = GetEnvW(L"LOCALAPPDATA");
    if (!local.empty()) extra.push_back(local + L"\\Microsoft\\WindowsApps");
    return proc::ResolveExecutable(L"wt.exe", extra);
}

const AgentSpec* FindAgent(std::string_view id) {
    for (const auto& tool : kAgents) {
        if (id == tool.id) return &tool;
    }
    return nullptr;
}

LaunchResult LaunchAgent(std::string_view id, const std::wstring& cwd, const std::wstring& extraArgs) {
    const auto* tool = FindAgent(id);
    if (!tool) {
        LaunchResult fail;
        fail.error = i18n::Fmt("err.badArg", "tool");
        return fail;
    }
    return LaunchTool(*tool, cwd, id == "cua" && extraArgs.empty() ? L"serve" : extraArgs);
}

LaunchResult LaunchApp(const std::wstring& path, const std::wstring& args, const std::wstring& cwd) {
    LaunchResult result;
    result.name = "app";
    std::wstring exe = ExpandEnv(path);
    if (exe.find(L'\\') == std::wstring::npos && exe.find(L'/') == std::wstring::npos) {
        exe = proc::ResolveExecutable(exe, {});
    }
    if (exe.empty() || !FileExists(exe)) {
        result.error = std::format("executable not found: {}", WideToUtf8(path));
        return result;
    }
    std::wstring work = cwd.empty() ? std::wstring() : ExpandEnv(cwd);
    DWORD err = 0;
    const auto cmd = PrepareCommand(exe, args, &result.error);
    if (cmd.executable.empty()) return result;
    DWORD pid = proc::LaunchDetached(cmd.executable, cmd.arguments, work, &err, false);
    if (pid == 0) {
        result.error = WinErrorUtf8(err);
        return result;
    }
    result.ok = true;
    result.pid = pid;
    return result;
}

Json Status(bool includeRunning) {
    std::lock_guard lock(launchMutex);
    const DWORD session = wts::CurrentSessionId();
    std::vector<proc::ProcessInfo> processes;
    if (includeRunning) processes = proc::ListProcesses(session);
    Json j = Json::object();
    j["sessionId"] = static_cast<int64_t>(includeRunning ? session : 0);
    Json agents = Json::array();
    const auto dirs = AgentDirs();
    for (const auto& tool : kAgents) {
        const auto path = proc::ResolveExecutable(tool.executable, dirs);
        const DWORD pid = includeRunning ? FindRunning(processes, std::wstring(tool.executable) + L".exe",
                                                       trackedAgents[&tool - kAgents]) : 0;
        Json app{{"id", tool.id}, {"label", tool.label}, {"present", !path.empty()},
                 {"path", WideToUtf8(path)}, {"running", pid != 0}};
        if (pid) app["pid"] = static_cast<int64_t>(pid);
        const std::string_view id = tool.id;
        if (id == "codex" || id == "claude" || id == "cua") j[id] = app;
        agents.push(std::move(app));
    }
    j["agents"] = std::move(agents);
    const auto wt = FindTerminal();
    j["wt"] = Json{{"present", !wt.empty()}, {"path", WideToUtf8(wt)}};
    return j;
}

}  // namespace astra::launcher
