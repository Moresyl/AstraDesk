#include "core/preconditions.h"

#include "core/background.h"
#include "core/i18n.h"
#include "core/log.h"
#include "core/pipe.h"
#include "core/process.h"
#include "core/wts.h"

#include <winsock2.h>
#include <ws2tcpip.h>

namespace astra {

namespace {

constexpr wchar_t kTerminalServerKey[] = L"SYSTEM\\CurrentControlSet\\Control\\Terminal Server";
constexpr wchar_t kWinStationsKey[] = L"SYSTEM\\CurrentControlSet\\Control\\Terminal Server\\WinStations";
constexpr wchar_t kTerminalServicesPolicyKey[] = L"SOFTWARE\\Policies\\Microsoft\\Windows NT\\Terminal Services";
constexpr wchar_t kCurrentVersionKey[] = L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion";

std::string Narrow(const std::wstring& w) { return WideToUtf8(w); }

Check Make(const char* id, CheckState state, const char* nameKey, std::string detail, std::string fix = {}) {
    Check c;
    c.id = id;
    c.state = state;
    c.name = i18n::Tr(nameKey);
    c.detail = std::move(detail);
    c.fix = std::move(fix);
    return c;
}

bool SocketOnce(const wchar_t* host, int port, int timeoutMs) {
    // Winsock is initialized lazily once per process; the doctor may run from the GUI,
    // the CLI or the seat host, all of which share this translation unit.
    static const bool wsaReady = [] {
        WSADATA data{};
        return WSAStartup(MAKEWORD(2, 2), &data) == 0;
    }();
    if (!wsaReady) return false;
    ADDRINFOW hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;
    PADDRINFOW res = nullptr;
    std::wstring portStr = std::to_wstring(port);
    if (GetAddrInfoW(host, portStr.c_str(), &hints, &res) != 0 || !res) return false;

    bool connected = false;
    for (PADDRINFOW ai = res; ai && !connected; ai = ai->ai_next) {
        SOCKET s = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (s == INVALID_SOCKET) continue;
        u_long nonBlocking = 1;
        ioctlsocket(s, FIONBIO, &nonBlocking);
        int rc = connect(s, ai->ai_addr, static_cast<int>(ai->ai_addrlen));
        if (rc == 0) {
            connected = true;
        } else if (WSAGetLastError() == WSAEWOULDBLOCK) {
            fd_set wfds, efds;
            FD_ZERO(&wfds);
            FD_ZERO(&efds);
            FD_SET(s, &wfds);
            FD_SET(s, &efds);
            timeval tv{timeoutMs / 1000, (timeoutMs % 1000) * 1000};
            int sel = select(0, nullptr, &wfds, &efds, &tv);
            if (sel > 0 && FD_ISSET(s, &wfds)) {
                int soerr = 0;
                int len = sizeof(soerr);
                getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&soerr), &len);
                connected = soerr == 0;
            }
        }
        closesocket(s);
    }
    FreeAddrInfoW(res);
    return connected;
}

}  // namespace

// ---------------------------------------------------------------- Check

Json Check::ToJson() const {
    Json j = Json::object();
    j["id"] = id;
    j["state"] = state == CheckState::Pass ? "pass" : state == CheckState::Warn ? "warn" : "fail";
    j["name"] = name;
    j["detail"] = detail;
    if (!fix.empty()) j["fix"] = fix;
    return j;
}

std::string Check::Line() const {
    const char* key = state == CheckState::Pass   ? "doctor.line.ok"
                      : state == CheckState::Warn ? "doctor.line.warn"
                                                  : "doctor.line.fail";
    std::string line = i18n::Fmt(key, name, detail);
    if (!fix.empty()) line += "\n" + i18n::Fmt("doctor.line.fix", fix);
    return line;
}

// ---------------------------------------------------------------- DoctorReport

Json DoctorReport::ToJson() const {
    Json j = Json::object();
    j["ok"] = ok();
    j["failures"] = failures;
    j["childSessionState"] = childSessionState;
    j["childSessionId"] = static_cast<int64_t>(childSessionId);
    j["warnings"] = warnings;
    Json arr = Json::array();
    for (const auto& c : checks) arr.push(c.ToJson());
    j["checks"] = std::move(arr);
    return j;
}

std::string DoctorReport::Text() const {
    std::string out;
    out += i18n::Tr("doctor.title");
    out += "\n\n";
    for (const auto& c : checks) {
        out += c.Line();
        out += "\n";
    }
    out += "\n";
    if (failures > 0) {
        out += i18n::Fmt("doctor.issues", failures);
        out += "\n";
        out += i18n::Tr("doctor.fixHint");
        out += "\n";
    } else if (warnings > 0) {
        out += i18n::Fmt("doctor.warnings", warnings);
        out += "\n";
    } else {
        out += i18n::Tr("doctor.ok");
        out += "\n";
    }
    return out;
}

// ---------------------------------------------------------------- precond

namespace precond {

int RdpPort() {
    DWORD port = 0;
    if (RegGetDword(HKEY_LOCAL_MACHINE, (std::wstring(kWinStationsKey) + L"\\RDP-Tcp").c_str(), L"PortNumber",
                    port) &&
        port > 0 && port <= 65535)
        return static_cast<int>(port);
    return 3389;
}

bool TcpListening(const wchar_t* host, int port, int timeoutMs) { return SocketOnce(host, port, timeoutMs); }

bool RdpListenerReachable(int* portOut) {
    int port = RdpPort();
    if (portOut) *portOut = port;
    return TcpListening(L"127.0.0.1", port) || TcpListening(L"::1", port);
}

bool RemoteDesktopAllowed() {
    DWORD deny = 1;
    if (!RegGetDword(HKEY_LOCAL_MACHINE, kTerminalServerKey, L"fDenyTSConnections", deny)) return false;
    return deny == 0;
}

std::optional<int> FrameInterval() {
    DWORD v = 0;
    if (!RegGetDword(HKEY_LOCAL_MACHINE, kWinStationsKey, L"DWMFRAMEINTERVAL", v)) return std::nullopt;
    return static_cast<int>(v);
}

bool GpuPreferred() {
    DWORD v = 0;
    return RegGetDword(HKEY_LOCAL_MACHINE, kTerminalServicesPolicyKey, L"bEnumerateHWBeforeSW", v) && v == 1;
}

namespace {
// Layout of RTL_OSVERSIONINFOW (winternl.h) without pulling in that header, which
// clashes with <windows.h> under WIN32_LEAN_AND_MEAN.
struct OsVersionInfo {
    ULONG size;
    ULONG major;
    ULONG minor;
    ULONG build;
    ULONG platformId;
    wchar_t csd[128];
};
}  // namespace

std::wstring WindowsProductName() {
    std::wstring v;
    RegGetString(HKEY_LOCAL_MACHINE, kCurrentVersionKey, L"ProductName", v);
    // Windows 11 still writes "Windows 10 ..." into ProductName; correct the label so
    // the doctor report matches what the user sees in Settings.
    if (WindowsBuild() >= 22000) {
        const std::wstring ten = L"Windows 10";
        if (v.rfind(ten, 0) == 0) v.replace(0, ten.size(), L"Windows 11");
    }
    return v;
}

std::wstring WindowsDisplayVersion() {
    std::wstring v;
    if (!RegGetString(HKEY_LOCAL_MACHINE, kCurrentVersionKey, L"DisplayVersion", v)) v.clear();
    return v;
}

DWORD WindowsBuild() {
    // CurrentBuildNumber is REG_SZ, so RegGetDword cannot read it. RtlGetVersion reports
    // the real build number regardless of the registry value's type or compatibility shims.
    using RtlGetVersionFn = LONG(WINAPI*)(OsVersionInfo*);
    static RtlGetVersionFn fn = [] {
        HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
        return ntdll ? reinterpret_cast<RtlGetVersionFn>(
                           reinterpret_cast<void*>(GetProcAddress(ntdll, "RtlGetVersion")))
                     : nullptr;
    }();
    if (fn) {
        OsVersionInfo info{};
        info.size = sizeof(info);
        if (fn(&info) == 0 && info.build != 0) return info.build;
    }
    std::wstring s;
    if (RegGetString(HKEY_LOCAL_MACHINE, kCurrentVersionKey, L"CurrentBuildNumber", s) && !s.empty()) {
        try {
            return static_cast<DWORD>(std::stoul(s));
        } catch (...) {
        }
    }
    return 0;
}

std::wstring WindowsEditionId() {
    std::wstring v;
    RegGetString(HKEY_LOCAL_MACHINE, kCurrentVersionKey, L"EditionID", v);
    return v;
}

bool IsHomeEdition() {
    std::wstring e = Lower(WindowsEditionId());
    return e == L"core" || e == L"coren" || e == L"coresinglelanguage" || e == L"corecountryspecific" ||
           e == L"starter" || e == L"startern";
}

bool SupportedWindowsBuild() { return WindowsBuild() >= 18362; }  // 1903

ExistingSeat ExistingChildSession(const std::string& channel) {
    ExistingSeat seat;
    const auto child = wts::ProbeChild();
    seat.unknown = child.state == wts::ChildState::Unknown;
    if (child.state != wts::ChildState::Present) return seat;
    seat.present = true;
    seat.sessionId = child.id;
    Json request = Json::object();
    request["op"] = "seat.identity";
    PipePeer peer;
    Json reply = PipeClient::Call(Paths::SeatPipe(channel), request, 800, {0, child.id}, &peer);
    const Json* result = reply.find("result");
    if (!reply.boolVal("ok") || !result || !result->isObject() ||
        result->intVal("pid") != peer.pid || result->intVal("sessionId") != child.id ||
        result->str("channel") != channel) return seat;
    const auto stateDir = Utf8ToWide(result->str("stateDir"));
    if (CompareStringOrdinal(stateDir.c_str(), -1, Paths::StateDir().c_str(), -1, TRUE) != CSTR_EQUAL) return seat;
    if (!peer.SameExecutable()) return seat;
    seat.hostPid = peer.pid;
    seat.ours = true;
    return seat;
}

DoctorReport Run(const std::string& channel) {
    DoctorReport report;
    auto add = [&](Check c) {
        if (c.state == CheckState::Fail) ++report.failures;
        if (c.state == CheckState::Warn) ++report.warnings;
        report.checks.push_back(std::move(c));
    };

    // Administrator rights (advisory only).
    if (proc::IsElevated())
        add(Make("elevated", CheckState::Pass, "doctor.elevated.name", i18n::Tr("doctor.elevated.ok")));
    else
        add(Make("elevated", CheckState::Warn, "doctor.elevated.name", i18n::Tr("doctor.elevated.warn")));

    // Windows version.
    {
        std::wstring product = WindowsProductName();
        DWORD build = WindowsBuild();
        if (SupportedWindowsBuild()) {
            std::string name = product.empty() ? "Windows" : Narrow(product);
            add(Make("os", CheckState::Pass, "doctor.os.name", i18n::Fmt("doctor.os.ok", name, build)));
        } else {
            std::string found = product.empty() ? ("build " + std::to_string(build)) : Narrow(product);
            add(Make("os", CheckState::Fail, "doctor.os.name", i18n::Fmt("doctor.os.fail", found)));
        }
    }

    // Edition (Home cannot host Remote Desktop).
    {
        std::wstring edition = WindowsEditionId();
        std::string name = edition.empty() ? std::string("Windows") : Narrow(edition);
        if (IsHomeEdition())
            add(Make("edition", CheckState::Fail, "doctor.edition.name", i18n::Fmt("doctor.edition.fail", name)));
        else
            add(Make("edition", CheckState::Pass, "doctor.edition.name", i18n::Fmt("doctor.edition.ok", name)));
    }

    // Remote Desktop host.
    if (RemoteDesktopAllowed()) {
        add(Make("rdp", CheckState::Pass, "doctor.rdp.name", i18n::Tr("doctor.rdp.ok")));
    } else {
        add(Make("rdp", CheckState::Fail, "doctor.rdp.name", i18n::Tr("doctor.rdp.fail"), i18n::Tr("doctor.rdp.fix")));
    }

    // Listener.
    {
        int port = RdpPort();
        if (RdpListenerReachable(&port)) {
            add(Make("listener", CheckState::Pass, "doctor.listener.name", i18n::Fmt("doctor.listener.ok", port)));
        } else {
            add(Make("listener", CheckState::Fail, "doctor.listener.name", i18n::Fmt("doctor.listener.fail", port),
                     i18n::Tr("doctor.listener.fix")));
        }
    }

    // Child sessions.
    if (wts::IsChildSessionsEnabled()) {
        add(Make("child", CheckState::Pass, "doctor.child.name", i18n::Tr("doctor.child.ok")));
    } else {
        add(Make("child", CheckState::Fail, "doctor.child.name", i18n::Tr("doctor.child.fail"),
                 i18n::Tr("doctor.child.fix")));
    }

    // Frame interval (optional).
    {
        auto interval = FrameInterval();
        if (interval && *interval == 15) {
            add(Make("fps", CheckState::Pass, "doctor.fps.name", i18n::Fmt("doctor.fps.ok", 15, 60)));
        } else {
            add(Make("fps", CheckState::Warn, "doctor.fps.name", i18n::Tr("doctor.fps.warn")));
        }
    }

    // GPU preference (optional).
    if (GpuPreferred())
        add(Make("gpu", CheckState::Pass, "doctor.gpu.name", i18n::Tr("doctor.gpu.ok")));
    else
        add(Make("gpu", CheckState::Warn, "doctor.gpu.name", i18n::Tr("doctor.gpu.warn")));

    // Existing child session.
    {
        ExistingSeat seat = ExistingChildSession(channel);
        report.childSessionId = seat.sessionId;
        report.childSessionState = seat.unknown ? "unknown" : !seat.present ? "empty" : seat.ours ? "ours" : "other";
        if (seat.unknown) {
            add(Make("existing", CheckState::Warn, "doctor.existing.name", i18n::Tr("doctor.existing.unknown")));
        } else if (!seat.present) {
            add(Make("existing", CheckState::Pass, "doctor.existing.name", i18n::Tr("doctor.existing.ok")));
        } else if (seat.ours) {
            add(Make("existing", CheckState::Warn, "doctor.existing.name",
                     i18n::Fmt("doctor.existing.warn", seat.sessionId)));
        } else {
            add(Make("existing", CheckState::Warn, "doctor.existing.name",
                     i18n::Fmt("doctor.existing.otherWarn", seat.sessionId)));
        }
    }

    // Background rendering.
    {
        rendering::Info info = rendering::Inspect();
        if (info.state == rendering::State::Ours) {
            add(Make("rendering", CheckState::Pass, "doctor.rendering.name", i18n::Tr("doctor.rendering.ok")));
        } else if (info.state == rendering::State::Unset) {
            add(Make("rendering", CheckState::Warn, "doctor.rendering.name", i18n::Tr("doctor.rendering.warn"),
                     i18n::Tr("doctor.rendering.fix")));
        } else {
            add(Make("rendering", CheckState::Warn, "doctor.rendering.name",
                     i18n::Fmt("doctor.rendering.foreign", info.value)));
        }
    }

    // Optional client applications belong to the explicit apps operation.
    return report;
}

}  // namespace precond
}  // namespace astra
