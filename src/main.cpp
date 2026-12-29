// AstraDesk entry point.
//
// The executable is GUI-subsystem (WIN32) so double-clicking it never flashes a
// console. The same binary is also the CLI, the MCP server, the seat host and the
// elevated setup helper: `wWinMain` dispatches on the first positional argument.
//
//   AstraDesk                       GUI daemon (main window + tray + viewer)
//   AstraDesk __seat-host ...       seat host inside the child session (internal)
//   AstraDesk __apply-setup ...     elevated setup worker (internal)
//   AstraDesk mcp                   stdio MCP server
//   AstraDesk selftest | __selftest pure logic self test
//   AstraDesk <command> ...         CLI (see cli/cli.cpp)

#include "cli/cli.h"
#include "core/common.h"
#include "core/i18n.h"
#include "core/log.h"
#include "core/settings.h"
#include "daemon/daemon.h"
#include "mcp/mcp.h"
#include "seat/seathost.h"
#include "selftest/selftest.h"
#include "selftest/bench.h"

#include <shellapi.h>

using namespace astra;

namespace {

using Args = std::vector<std::wstring>;

std::wstring LogPath() { return Paths::StateDir() + L"\\astradesk.log"; }

int ParseInt(const std::wstring& s, int def) {
    try {
        return std::stoi(s);
    } catch (...) {
        return def;
    }
}

// "--name value" or "--name=value".
bool TakeOpt(const Args& args, size_t& i, const std::wstring& name, std::wstring& out) {
    const std::wstring prefix = name + L"=";
    if (args[i] == name) {
        if (i + 1 >= args.size()) return false;
        out = args[++i];
        return true;
    }
    if (args[i].rfind(prefix, 0) == 0) {
        out = args[i].substr(prefix.size());
        return true;
    }
    return false;
}

bool IsOneOf(const std::wstring& s, std::initializer_list<const wchar_t*> names) {
    for (const wchar_t* n : names) {
        if (s == n) return true;
    }
    return false;
}

// Options that consume the next argument when written without '='.
bool TakesValue(const std::wstring& a) {
    return IsOneOf(a, {L"--channel", L"--agent", L"--token", L"--width", L"--height", L"--scale", L"--daemon-pid"});
}

// First positional argument, skipping options and their values. Empty when the
// command line only contains options (which means "start the GUI").
std::wstring FindCommand(const Args& args) {
    for (size_t i = 0; i < args.size(); ++i) {
        const std::wstring& a = args[i];
        if (a.size() >= 2 && a[0] == L'-') {
            if (a.find(L'=') == std::wstring::npos && TakesValue(a)) ++i;
            continue;
        }
        return a;
    }
    return {};
}

}  // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) {
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    Args raw;
    if (argv) {
        for (int i = 1; i < argc; ++i) raw.emplace_back(argv[i]);
        LocalFree(argv);
    }

    // ---------------------------------------------------------------- global pre-scan
    // --state-dir, --lang and --debug must be known before anything touches the
    // state directory, the log or the i18n table.
    Args args;
    std::wstring stateDir;
    std::wstring langCode;
    bool hasLang = false;
    bool debug = false;
    for (size_t i = 0; i < raw.size(); ++i) {
        std::wstring v;
        // A launcher's flags can have the same names as AstraDesk's flags.
        // Protect both the literal tail and the value of e.g. --arg --lang
        // across this pass and the CLI's global option scan.
        if (raw[i] == L"--") {
            args.insert(args.end(), raw.begin() + i, raw.end());
            break;
        }
        if (i + 1 < raw.size() && IsOneOf(raw[i], {L"--arg", L"--args", L"--cwd", L"--name", L"--id",
                                                   L"--value", L"--query", L"--kind"})) {
            args.push_back(raw[i] + L"=" + raw[i + 1]);
            ++i;
            continue;
        }
        if (raw[i] == L"--state-dir" || raw[i].rfind(L"--state-dir=", 0) == 0) {
            if (TakeOpt(raw, i, L"--state-dir", v) && !v.empty()) stateDir = v;
            continue;
        }
        if (raw[i] == L"--lang" || raw[i].rfind(L"--lang=", 0) == 0) {
            if (TakeOpt(raw, i, L"--lang", v)) {
                langCode = v;
                hasLang = true;
            }
            continue;
        }
        if (raw[i] == L"--debug") {
            debug = true;
            continue;
        }
        args.push_back(raw[i]);
    }

    if (!stateDir.empty()) Paths::SetStateDir(stateDir);
    log::Init(LogPath(), debug);
    ScopeExit logGuard([] { log::Shutdown(); });

    if (hasLang) {
        if (auto l = i18n::Parse(WideToUtf8(langCode))) i18n::Set(*l);
        else i18n::Set(i18n::System());
    } else {
        Settings::Load().ApplyLanguage();
    }

    // ---------------------------------------------------------------- dispatch
    const std::wstring cmd = FindCommand(args);

    if (cmd == L"__seat-host") {
        std::string channel = "main";
        DWORD daemonPid = 0;
        for (size_t i = 0; i < args.size(); ++i) {
            std::wstring v;
            if (TakeOpt(args, i, L"--channel", v)) channel = Paths::SanitizeChannel(WideToUtf8(v));
            else if (TakeOpt(args, i, L"--daemon-pid", v)) daemonPid = static_cast<DWORD>(std::max(0, ParseInt(v, 0)));
        }
        log::Info("seat host: starting on channel {} (daemon pid {})", channel, daemonPid);
        const int rc = seat::RunSeatHost(channel, daemonPid);
        log::Shutdown();
        return rc;
    }
    if (cmd == L"bench") return bench::Run(args);
    if (cmd == L"mcp" || cmd == L"bridge") {
        Args rest;
        bool seen = false;
        for (const auto& a : args) {
            if (!seen && a == cmd) {
                seen = true;
                continue;
            }
            rest.push_back(a);
        }
        return cmd == L"bridge" ? mcp::RunBridge(rest) : mcp::Run(rest);
    }
    if (cmd == L"selftest" || cmd == L"__selftest") {
        Args rest;
        bool seen = false;
        for (size_t i = 0; i < args.size(); ++i) {
            // A fixture runs inside its caller's session and never opens a daemon channel.
            std::wstring channel;
            if (TakeOpt(args, i, L"--channel", channel)) continue;
            if (!seen && args[i] == cmd) {
                seen = true;
                continue;
            }
            rest.push_back(args[i]);
        }
        return selftest::Run(rest);
    }

    // Everything else with a command word is the CLI (including help/version and
    // the internal __apply-setup worker).
    if (!cmd.empty()) return cli::Run(args);

    // No command word: flags only. --help / --version still go to the CLI.
    for (const auto& a : args) {
        if (IsOneOf(a, {L"--help", L"-h", L"-?", L"--version", L"-v"})) return cli::Run(args);
    }

    // ---------------------------------------------------------------- GUI daemon
    daemon::DaemonOptions opt;
    for (size_t i = 0; i < args.size(); ++i) {
        std::wstring v;
        if (TakeOpt(args, i, L"--channel", v)) opt.channel = WideToUtf8(v);
        else if (TakeOpt(args, i, L"--width", v)) opt.width = ParseInt(v, 1920);
        else if (TakeOpt(args, i, L"--height", v)) opt.height = ParseInt(v, 1080);
        else if (TakeOpt(args, i, L"--scale", v)) opt.scale = ParseInt(v, 100);
        else if (args[i] == L"--minimized") opt.minimized = true;
        else if (IsOneOf(args[i], {L"--hidden", L"--background", L"--tray", L"--no-window"}))
            opt.hidden = true;
        else if (args[i] == L"--sign-in") opt.signIn = true;
        else if (args[i] == L"--no-sign-in") opt.signIn = false;
        else if (args[i] == L"--windows-keys") opt.windowsKeys = true;
        else if (args[i] == L"--no-windows-keys") opt.windowsKeys = false;
        else if (args[i] == L"--clipboard") opt.clipboard = true;
        else if (args[i] == L"--audio") opt.audio = true;
        else log::Debug("main: ignoring option {}", WideToUtf8(args[i]));
    }
    if (hasLang) opt.language = WideToUtf8(langCode);

    daemon::Daemon daemon(std::move(opt));
    return daemon.Run(instance);
}
