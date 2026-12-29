#include "core/setup.h"

#include "core/background.h"
#include "core/i18n.h"
#include "core/log.h"
#include "core/preconditions.h"
#include "core/process.h"
#include "core/wts.h"

#include <shellapi.h>
#include <winsvc.h>

namespace astra {

Json SetupResult::ToJson() const {
    Json j = Json::object();
    j["ok"] = ok();
    Json d = Json::array(), s = Json::array(), f = Json::array();
    for (const auto& x : done) d.push(x);
    for (const auto& x : skipped) s.push(x);
    for (const auto& x : failed) f.push(x);
    j["done"] = std::move(d);
    j["skipped"] = std::move(s);
    j["failed"] = std::move(f);
    j["rebootSuggested"] = rebootSuggested;
    return j;
}

namespace setup {

namespace {

constexpr wchar_t kTerminalServerKey[] = L"SYSTEM\\CurrentControlSet\\Control\\Terminal Server";
constexpr wchar_t kWinStationsKey[] = L"SYSTEM\\CurrentControlSet\\Control\\Terminal Server\\WinStations";
constexpr wchar_t kTerminalServicesPolicyKey[] = L"SOFTWARE\\Policies\\Microsoft\\Windows NT\\Terminal Services";

// Never use the user-selected state directory as authority for elevated writes.
constexpr wchar_t kBackupKey[] = L"SOFTWARE\\AstraDesk\\Setup";
struct Setting {
    const wchar_t* key;
    const wchar_t* name;
    DWORD target;
};
constexpr Setting kChildren{nullptr, L"ChildrenEnabled", 1};
constexpr Setting kFps{kWinStationsKey, L"DWMFRAMEINTERVAL", 15};
constexpr Setting kGpu{kTerminalServicesPolicyKey, L"bEnumerateHWBeforeSW", 1};

template <typename T>
std::optional<T> ReadNumber(const wchar_t* key, const wchar_t* name) {
    T value{};
    DWORD size = sizeof(value);
    const auto status = RegGetValueW(HKEY_LOCAL_MACHINE, key, name,
                                     sizeof(T) == 8 ? RRF_RT_REG_QWORD : RRF_RT_REG_DWORD,
                                     nullptr, &value, &size);
    if (status == ERROR_FILE_NOT_FOUND || status == ERROR_PATH_NOT_FOUND) return std::nullopt;
    if (status != ERROR_SUCCESS) throw std::runtime_error(WinErrorUtf8(status));
    if (size != sizeof(value)) throw std::runtime_error("Unexpected registry value size");
    return value;
}

std::optional<DWORD> Current(const Setting& setting) {
    if (setting.key) return ReadNumber<DWORD>(setting.key, setting.name);
    const auto children = wts::ChildSessionsEnabled();
    if (!children) throw std::runtime_error("WTSIsChildSessionsEnabled failed");
    return *children ? 1 : 0;
}

struct Decision {
    std::optional<DWORD> current;
    std::optional<uint64_t> saved;
    Change change;
};

Decision Inspect(const Setting& setting, bool undo) {
    auto current = Current(setting);
    auto saved = ReadNumber<uint64_t>(kBackupKey, setting.name);
    if (saved && (*saved > uint64_t{MAXDWORD} + 1 || (!setting.key && *saved != 1)))
        throw std::runtime_error("Invalid machine backup, no changes made");
    return {current, saved, DecideChange(undo, current, setting.target, saved.has_value())};
}

const char* Describe(Change change) {
    switch (change) {
        case Change::Set: return "set";
        case Change::Restore: return "restore";
        case Change::Preserve: return "preserveExternalChange";
        default: return "leave";
    }
}

void CheckVacant() {
    const auto seat = wts::ProbeChild();
    if (seat.state == wts::ChildState::Unknown) throw std::runtime_error(i18n::Tr("doctor.existing.unknown"));
    if (seat.state == wts::ChildState::Present)
        throw std::runtime_error(i18n::Fmt("setup.occupied", seat.id));
}

void WriteSetting(const Setting& setting, std::optional<DWORD> value) {
    CheckVacant();
    if (!setting.key) {
        if (!value || !wts::EnableChildSessions(*value != 0))
            throw std::runtime_error("WTSEnableChildSessions failed");
    } else if (value ? !RegSetDword(HKEY_LOCAL_MACHINE, setting.key, setting.name, *value)
                     : !RegDeleteValue(HKEY_LOCAL_MACHINE, setting.key, setting.name)) {
        throw std::runtime_error("Cannot write " + WideToUtf8(setting.name));
    }
}

void ApplySetting(const Setting& setting, const Decision& decision) {
    if (decision.change == Change::Leave) return;
    if (Current(setting) != decision.current || ReadNumber<uint64_t>(kBackupKey, setting.name) != decision.saved)
        throw std::runtime_error("Setting changed during setup, please retry");
    if (decision.change == Change::Set) {
        RegKey key;
        if (!key.Create(HKEY_LOCAL_MACHINE, kBackupKey, KEY_SET_VALUE))
            throw std::runtime_error("Could not open setup backup key");
        const uint64_t saved = decision.current ? static_cast<uint64_t>(*decision.current) + 1 : 0;
        WriteSetting(setting, setting.target);
        const auto status = RegSetValueExW(key.get(), setting.name, 0, REG_QWORD,
                                           reinterpret_cast<const BYTE*>(&saved), sizeof(saved));
        if (status != ERROR_SUCCESS) {
            if (Current(setting) == setting.target) WriteSetting(setting, decision.current);
            throw std::runtime_error("Could not save setup backup: " + WinErrorUtf8(status));
        }
        return;
    }
    if (decision.change == Change::Restore) {
        std::optional<DWORD> original;
        if (*decision.saved) original = static_cast<DWORD>(*decision.saved - 1);
        WriteSetting(setting, original);
    }
    if (!RegDeleteValue(HKEY_LOCAL_MACHINE, kBackupKey, setting.name))
        throw std::runtime_error("Could not clear setup backup");
}

struct ServiceStatus {
    DWORD state = SERVICE_STOPPED;
};

bool QueryStatus(SC_HANDLE svc, ServiceStatus& out) {
    SERVICE_STATUS_PROCESS ssp{};
    DWORD needed = 0;
    if (!QueryServiceStatusEx(svc, SC_STATUS_PROCESS_INFO, reinterpret_cast<LPBYTE>(&ssp), sizeof(ssp), &needed))
        return false;
    out.state = ssp.dwCurrentState;
    return true;
}

bool WaitForState(SC_HANDLE svc, DWORD want, int timeoutMs) {
    uint64_t deadline = NowMs() + static_cast<uint64_t>(std::max(0, timeoutMs));
    for (;;) {
        ServiceStatus st;
        if (!QueryStatus(svc, st)) return false;
        if (st.state == want) return true;
        if (NowMs() >= deadline) return false;
        Sleep(100);
    }
}

void StartService(SC_HANDLE svc, const wchar_t* name) {
    ServiceStatus st;
    if (!QueryStatus(svc, st)) throw std::runtime_error(WinErrorUtf8(GetLastError()));
    if (st.state == SERVICE_STOP_PENDING) {
        if (!WaitForState(svc, SERVICE_STOPPED, 20000))
            throw std::runtime_error("service did not finish stopping");
        st.state = SERVICE_STOPPED;
    }
    if (st.state == SERVICE_PAUSED) {
        SERVICE_STATUS ss{};
        if (!ControlService(svc, SERVICE_CONTROL_CONTINUE, &ss))
            throw std::runtime_error(WinErrorUtf8(GetLastError()));
    } else if (st.state == SERVICE_STOPPED) {
        if (!StartServiceW(svc, 0, nullptr)) {
            DWORD err = GetLastError();
            if (err != ERROR_SERVICE_ALREADY_RUNNING)
                throw std::runtime_error(WinErrorUtf8(err));
        }
    }
    if (!WaitForState(svc, SERVICE_RUNNING, 20000))
        throw std::runtime_error(std::string("service ") + WideToUtf8(name) + " did not reach Running");
}

std::string EnsureListener() {
    SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (!scm) throw std::runtime_error(WinErrorUtf8(GetLastError()));
    SC_HANDLE svc = OpenServiceW(scm, L"TermService", SERVICE_QUERY_STATUS | SERVICE_START | SERVICE_PAUSE_CONTINUE);
    if (!svc) {
        DWORD err = GetLastError();
        CloseServiceHandle(scm);
        throw std::runtime_error(WinErrorUtf8(err));
    }
    ScopeExit cleanup([&] {
        CloseServiceHandle(svc);
        CloseServiceHandle(scm);
    });

    ServiceStatus st;
    if (!QueryStatus(svc, st)) throw std::runtime_error(WinErrorUtf8(GetLastError()));
    const bool running = st.state == SERVICE_RUNNING;
    if (!running) StartService(svc, L"TermService");

    uint64_t deadline = NowMs() + 20000;
    for (;;) {
        if (precond::RdpListenerReachable()) {
            return running ? "TermService already running, listener reachable" : "TermService started, listener reachable";
        }
        if (NowMs() >= deadline) break;
        Sleep(250);
    }
    throw std::runtime_error("Loopback RDP listener unavailable. TermService was left running. Check policy or retry after a reboot.");
}

}  // namespace

Json Preview(const SetupOptions& options) {
    const auto child = wts::ProbeChild();
    Json out{{"dryRun", true}, {"undo", options.undo}, {"requiresElevationToApply", true},
             {"childSessionState", child.state == wts::ChildState::Present ? "present" :
                                   child.state == wts::ChildState::Empty ? "empty" : "unknown"},
             {"childSessionId", child.id}, {"willLogoff", false}, {"willRestartService", false},
             {"canApply", child.state == wts::ChildState::Empty}};
    try {
        Json actions = Json::object();
        actions["childSessions"] = Describe(Inspect(kChildren, options.undo).change);
        if (options.undo || options.setFps) actions["fps"] = Describe(Inspect(kFps, options.undo).change);
        if (options.undo || options.useGpu) actions["gpu"] = Describe(Inspect(kGpu, options.undo).change);
        if (!options.undo) {
            actions["remoteDesktop"] = precond::RemoteDesktopAllowed() ? "leave" : "enable";
            actions["service"] = "ensureRunning";
            actions["rendering"] = rendering::Inspect().state == rendering::State::Unset ? "set" : "leave";
        }
        out["actionsIfVacant"] = std::move(actions);
        out["ok"] = true;
    } catch (const std::exception& ex) {
        out["canApply"] = false;
        out["ok"] = false;
        out["error"] = ex.what();
    }
    return out;
}

SetupResult ApplyMachine(const SetupOptions& options) {
    if (!proc::IsElevated()) throw std::runtime_error("setup must run elevated");

    SetupResult result;
    // Serialize machine-wide backups, including concurrent UAC launches.
    UniqueHandle mutex(CreateMutexW(nullptr, FALSE, L"Global\\AstraDesk.MachineSetup"));
    const DWORD wait = mutex ? WaitForSingleObject(mutex.get(), 0) : WAIT_FAILED;
    if (wait != WAIT_OBJECT_0 && wait != WAIT_ABANDONED) {
        result.failed.push_back("Could not acquire exclusive setup access.");
        return result;
    }
    ScopeExit unlock([&] { ReleaseMutex(mutex.get()); });
    try {
        CheckVacant();
    } catch (const std::exception& ex) {
        result.failed.push_back(ex.what());
        return result;
    }
    auto tryStep = [&](const char* labelKey, const std::function<std::string()>& step) {
        std::string label = i18n::Tr(labelKey);
        try {
            std::string detail = step();
            result.done.push_back(label + ": " + detail);
            log::Info("setup: {}: {}", label, detail);
        } catch (const std::exception& ex) {
            result.failed.push_back(label + ": " + ex.what());
            log::Error("setup step '{}' failed: {}", label, ex.what());
        }
    };

    auto apply = [&](const Setting& setting) {
        const auto name = WideToUtf8(setting.name);
        try {
            CheckVacant();
            const auto decision = Inspect(setting, options.undo);
            ApplySetting(setting, decision);
            if (decision.change == Change::Leave || decision.change == Change::Preserve) {
                result.skipped.push_back(name + ": " + Describe(decision.change));
            } else {
                result.done.push_back(name + ": " + Describe(decision.change));
                if (setting.key) result.rebootSuggested = true;
            }
        } catch (const std::exception& ex) {
            result.failed.push_back(name + ": " + ex.what());
        }
    };

    if (options.undo) {
        apply(kGpu);
        apply(kFps);
        apply(kChildren);
        result.skipped.push_back("Remote Desktop, firewall and services left unchanged. Use rendering restore for HKCU.");
        return result;
    }

    if (precond::RemoteDesktopAllowed()) {
        result.skipped.push_back("Remote Desktop host was already enabled.");
    } else {
        tryStep("setup.rdp", [&]() -> std::string {
            CheckVacant();
            if (!RegSetDword(HKEY_LOCAL_MACHINE, kTerminalServerKey, L"fDenyTSConnections", 0))
                throw std::runtime_error(WinErrorUtf8(GetLastError()));
            return "fDenyTSConnections = 0 (no firewall rule was added; existing rules determine network access)";
        });
    }

    tryStep("setup.service", [&]() -> std::string {
        CheckVacant();
        return EnsureListener();
    });
    if (!result.ok()) result.rebootSuggested = true;
    apply(kChildren);
    if (options.setFps) apply(kFps);
    if (options.useGpu) apply(kGpu);

    return result;
}

static int RelaunchElevated(const SetupOptions& options) {
    std::wstring arguments = L"__apply-setup";
    if (options.undo) arguments += L" --undo";
    if (options.setFps) arguments += L" --fps";
    if (options.useGpu) arguments += L" --gpu";
    std::wstring exe = Paths::ExePath();
    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC;
    sei.lpVerb = L"runas";
    sei.lpFile = exe.c_str();
    sei.lpParameters = arguments.c_str();
    sei.nShow = SW_SHOWNORMAL;
    if (!ShellExecuteExW(&sei)) {
        DWORD err = GetLastError();
        if (err == ERROR_CANCELLED) return 1223;
        log::Error("elevation failed: {}", WinErrorUtf8(err));
        return static_cast<int>(err ? err : 1);
    }
    if (!sei.hProcess) return ERROR_INVALID_HANDLE;
    UniqueHandle child(sei.hProcess);
    if (WaitForSingleObject(child.get(), INFINITE) != WAIT_OBJECT_0) return 1;
    DWORD code = 0;
    if (!GetExitCodeProcess(child.get(), &code)) return 1;
    return static_cast<int>(code);
}

SetupResult Run(const SetupOptions& options) {
    SetupResult result;
    try {
        CheckVacant();
        if (proc::IsElevated()) {
            result = ApplyMachine(options);
        } else {
            int code = RelaunchElevated(options);
            if (code == ERROR_CANCELLED) throw std::runtime_error(i18n::Tr("setup.cancelled"));
            if (code != 0) throw std::runtime_error(std::format("Elevated setup failed (exit {})", code));
            result.done.push_back(i18n::Tr(options.undo ? "setup.undoDone" : "setup.done"));
            result.rebootSuggested = options.setFps || options.useGpu || options.undo;
        }
        if (result.ok() && !options.undo) {
            CheckVacant();
            std::string detail, error;
            if (!rendering::Configure(&detail, &error)) throw std::runtime_error(error);
            result.done.push_back(detail);
        }
    } catch (const std::exception& ex) {
        result.failed.emplace_back(ex.what());
    }
    return result;
}

}  // namespace setup
}  // namespace astra
