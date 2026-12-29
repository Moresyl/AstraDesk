#include "core/process.h"

#include "core/log.h"

#include <sddl.h>
#include <shlobj.h>
#include <taskschd.h>
#include <tlhelp32.h>
#include <userenv.h>
#include <wtsapi32.h>
#include <winsvc.h>

// secur32.dll: GetUserNameExW (NameSamCompatible).
#define SECURITY_WIN32
#include <security.h>
#include <secext.h>

namespace astra::proc {

using namespace astra;

std::wstring QuoteArg(const std::wstring& s) {
    if (!s.empty() && s.find_first_of(L" \t\"") == std::wstring::npos) return s;
    std::wstring out = L"\"";
    size_t backslashes = 0;
    for (wchar_t c : s) {
        if (c == L'\\') {
            ++backslashes;
        } else if (c == L'"') {
            out.append(backslashes * 2 + 1, L'\\');
            out.push_back(L'"');
            backslashes = 0;
        } else {
            out.append(backslashes, L'\\');
            backslashes = 0;
            out.push_back(c);
        }
    }
    out.append(backslashes * 2, L'\\');
    out.push_back(L'"');
    return out;
}

namespace {

std::wstring ModuleFileName(HMODULE mod) {
    std::wstring buf(32768, L'\0');
    DWORD n = GetModuleFileNameW(mod, buf.data(), static_cast<DWORD>(buf.size()));
    buf.resize(n);
    return buf;
}

bool MakePipe(UniqueHandle& read, UniqueHandle& write, SECURITY_ATTRIBUTES& sa) {
    HANDLE r = nullptr, w = nullptr;
    if (!CreatePipe(&r, &w, &sa, 65536)) return false;
    read.Reset(r);
    write.Reset(w);
    return SetHandleInformation(r, HANDLE_FLAG_INHERIT, 0) != FALSE;
}

// Peek first so a descendant holding an inherited writer cannot block shutdown.
// Return to the wait loop after a bounded burst to give both streams equal time.
bool DrainReady(UniqueHandle& pipe, bool isError, const CapturedChild::Sink& sink) {
    char buffer[16384];
    bool consumed = false;
    for (int i = 0; pipe && i < 8; ++i) {
        DWORD available = 0;
        if (!PeekNamedPipe(pipe.get(), nullptr, 0, nullptr, &available, nullptr)) {
            pipe.Reset();
            break;
        }
        if (available == 0) break;
        DWORD n = 0;
        if (!ReadFile(pipe.get(), buffer, std::min<DWORD>(available, sizeof(buffer)), &n, nullptr) || !n) {
            pipe.Reset();
            break;
        }
        sink(isError, {buffer, n});
        consumed = true;
    }
    return consumed;
}

}  // namespace

CapturedChild::~CapturedChild() {
    if (process_ && WaitForSingleObject(process_.get(), 0) == WAIT_TIMEOUT) Terminate();
}

void CapturedChild::Terminate() {
    if (!job_ || !TerminateJobObject(job_.get(), 1)) TerminateProcess(process_.get(), 1);
    WaitForSingleObject(process_.get(), 2000);
}

bool CapturedChild::Start(const std::wstring& commandLine, const std::wstring& cwd, bool breakaway,
                          std::string* error, bool useJob, std::wstring desktop) {
    auto fail = [&](DWORD code) {
        if (error) *error = WinErrorUtf8(code);
        return false;
    };
    if (pid_ || commandLine.empty() || commandLine.find(L'\0') != std::wstring::npos)
        return fail(ERROR_INVALID_PARAMETER);
    SECURITY_ATTRIBUTES sa{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    UniqueHandle outWrite, errWrite;
    if (!MakePipe(out_, outWrite, sa) || !MakePipe(err_, errWrite, sa)) return fail(GetLastError());
    UniqueHandle input(CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING,
                                   FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!input) return fail(GetLastError());

    STARTUPINFOEXW si{};
    si.StartupInfo.cb = sizeof(si);
    // Only the UIA self-test supplies a private test desktop. Normal jobs inherit the seat.
    si.StartupInfo.lpDesktop = desktop.empty() ? nullptr : desktop.data();
    si.StartupInfo.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.StartupInfo.wShowWindow = SW_HIDE;
    si.StartupInfo.hStdInput = input.get();
    si.StartupInfo.hStdOutput = outWrite.get();
    si.StartupInfo.hStdError = errWrite.get();

    // Parallel launches must never inherit each other's pipe writers.
    SIZE_T size = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
    if (!size) return fail(GetLastError());
    std::vector<unsigned char> storage(size);
    si.lpAttributeList = reinterpret_cast<PPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
    if (!InitializeProcThreadAttributeList(si.lpAttributeList, 1, 0, &size)) return fail(GetLastError());
    ScopeExit cleanup([&] { DeleteProcThreadAttributeList(si.lpAttributeList); });
    HANDLE handles[] = {input.get(), outWrite.get(), errWrite.get()};
    if (!UpdateProcThreadAttribute(si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                   handles, sizeof(handles), nullptr, nullptr)) return fail(GetLastError());

    PROCESS_INFORMATION pi{};
    auto command = commandLine;
    DWORD flags = CREATE_NO_WINDOW | CREATE_SUSPENDED | EXTENDED_STARTUPINFO_PRESENT;
    if (breakaway) flags |= CREATE_BREAKAWAY_FROM_JOB;
    started_ = NowMs();
    if (!CreateProcessW(nullptr, command.data(), nullptr, nullptr, TRUE, flags, nullptr,
                        cwd.empty() ? nullptr : cwd.c_str(), &si.StartupInfo, &pi)) return fail(GetLastError());
    process_.Reset(pi.hProcess);
    UniqueHandle thread(pi.hThread);
    pid_ = pi.dwProcessId;
    if (useJob) job_.Reset(CreateJobObjectW(nullptr, nullptr));
    if (job_) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION info{};
        info.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (!SetInformationJobObject(job_.get(), JobObjectExtendedLimitInformation, &info, sizeof(info)) ||
            !AssignProcessToJobObject(job_.get(), process_.get())) {
            log::Warn("exec: job unavailable ({}), using process cancellation", GetLastError());
            job_.Reset();
        }
    }
    if (ResumeThread(thread.get()) == static_cast<DWORD>(-1)) {
        const DWORD code = GetLastError();
        Terminate();
        return fail(code);
    }
    return true;
}

CaptureResult CapturedChild::Wait(uint32_t timeoutMs, std::stop_token stop, const Sink& sink) {
    CaptureResult r;
    if (!process_) {
        r.spawnError = WinErrorUtf8(ERROR_INVALID_HANDLE);
        return r;
    }
    r.started = true;
    for (;;) {
        bool data = DrainReady(out_, false, sink);
        data = DrainReady(err_, true, sink) || data;
        const DWORD wait = WaitForSingleObject(process_.get(), data ? 0 : 10);
        if (wait == WAIT_OBJECT_0) break;
        r.cancelled = stop.stop_requested();
        r.timedOut = timeoutMs != INFINITE && NowMs() - started_ >= timeoutMs && !r.cancelled;
        if (wait == WAIT_FAILED || r.timedOut || r.cancelled) {
            if (wait == WAIT_FAILED) r.spawnError = WinErrorUtf8(GetLastError());
            Terminate();
            break;
        }
    }
    if (!GetExitCodeProcess(process_.get(), &r.exitCode)) r.exitCode = 1;
    job_.Reset();
    // More than the kernel buffer capacity, bounded even without a job object.
    for (int i = 0; i < 4; ++i) {
        bool got = DrainReady(out_, false, sink);
        if (!DrainReady(err_, true, sink) && !got) break;
        if (i == 3) r.truncated = true;
    }
    process_.Reset();
    out_.Reset();
    err_.Reset();
    r.elapsedMs = NowMs() - started_;
    return r;
}

CaptureResult RunCapture(const std::wstring& commandLine, const std::wstring& cwd, uint32_t timeoutMs,
                         bool breakaway) {
    CapturedChild child;
    CaptureResult result;
    if (!child.Start(commandLine, cwd, breakaway, &result.spawnError)) return result;
    std::string out, err;
    bool truncated = false;
    result = child.Wait(timeoutMs, {}, [&](bool isError, std::string_view bytes) {
        auto& dest = isError ? err : out;
        const auto n = std::min(bytes.size(), (2u << 20) - dest.size());
        dest.append(bytes.data(), n);
        truncated |= n < bytes.size();
    });
    result.truncated |= truncated;
    result.output = SanitizeUtf8(out);
    result.error = SanitizeUtf8(err);
    return result;
}

std::wstring ShellCommand(const std::wstring& command) {
    auto shell = GetEnvW(L"ComSpec");
    if (shell.empty()) shell = L"cmd.exe";
    return QuoteArg(shell) + L" /d /v:off /s /c \"" + command + L"\"";
}

CaptureResult RunShell(const std::wstring& command, const std::wstring& cwd, uint32_t timeoutMs) {
    return RunCapture(ShellCommand(command), cwd, timeoutMs);
}

std::vector<ProcessInfo> ListProcesses(std::optional<DWORD> sessionId) {
    std::vector<ProcessInfo> out;
    DWORD level = 1;
    PWTS_PROCESS_INFO_EXW info = nullptr;
    DWORD count = 0;
    DWORD filter = sessionId ? *sessionId : 0xFFFFFFFF;
    if (!WTSEnumerateProcessesExW(WTS_CURRENT_SERVER_HANDLE, &level, filter, reinterpret_cast<LPWSTR*>(&info), &count))
        return out;
    for (DWORD i = 0; i < count; ++i) {
        ProcessInfo p;
        p.pid = info[i].ProcessId;
        p.sessionId = info[i].SessionId;
        // WTS_PROCESS_INFO_EXW does not expose the parent pid; leave it 0.
        p.parentPid = 0;
        p.workingSetBytes = info[i].WorkingSetSize;
        p.name = info[i].pProcessName ? info[i].pProcessName : L"";
        out.push_back(std::move(p));
    }
    if (info) WTSFreeMemoryExW(WTSTypeProcessInfoLevel1, info, count);
    return out;
}

std::vector<ProcessEntry> ListSessionProcesses(DWORD sessionId) {
    std::vector<ProcessEntry> out;
    DWORD level = 1;
    PWTS_PROCESS_INFO_EXW info = nullptr;
    DWORD count = 0;
    if (!WTSEnumerateProcessesExW(WTS_CURRENT_SERVER_HANDLE, &level, sessionId, reinterpret_cast<LPWSTR*>(&info), &count))
        return out;
    for (DWORD i = 0; i < count; ++i) {
        ProcessEntry e;
        e.pid = info[i].ProcessId;
        e.name = info[i].pProcessName ? info[i].pProcessName : L"";
        e.workingSetBytes = info[i].WorkingSetSize;
        if (info[i].pUserSid && IsValidSid(info[i].pUserSid)) {
            DWORD nameLen = 0, domainLen = 0;
            SID_NAME_USE use{};
            if (LookupAccountSidW(nullptr, info[i].pUserSid, nullptr, &nameLen, nullptr, &domainLen, &use) ||
                GetLastError() == ERROR_INSUFFICIENT_BUFFER) {
                std::wstring n(nameLen, L'\0'), d(domainLen, L'\0');
                if (LookupAccountSidW(nullptr, info[i].pUserSid, n.data(), &nameLen, d.data(), &domainLen, &use)) {
                    n.resize(nameLen);
                    d.resize(domainLen);
                    e.user = d.empty() ? n : d + L"\\" + n;
                }
            }
            if (e.user.empty()) {
                LPWSTR s = nullptr;
                if (ConvertSidToStringSidW(info[i].pUserSid, &s)) {
                    e.user = s;
                    LocalFree(s);
                }
            }
        }
        out.push_back(std::move(e));
    }
    if (info) WTSFreeMemoryExW(WTSTypeProcessInfoLevel1, info, count);
    std::sort(out.begin(), out.end(), [](const ProcessEntry& a, const ProcessEntry& b) {
        std::wstring an = Lower(a.name), bn = Lower(b.name);
        if (an != bn) return an < bn;
        return a.pid < b.pid;
    });
    return out;
}

bool KillProcess(DWORD pid, DWORD* error) {
    if (pid == 0 || pid == 4 || pid == GetCurrentProcessId()) {
        if (error) *error = ERROR_INVALID_PARAMETER;
        return false;
    }
    HANDLE h = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, pid);
    if (!h) {
        if (error) *error = GetLastError();
        return false;
    }
    DWORD sid = 0, self = 0;
    if (!ProcessIdToSessionId(pid, &sid) || !ProcessIdToSessionId(GetCurrentProcessId(), &self) || sid != self) {
        CloseHandle(h);
        if (error) *error = ERROR_ACCESS_DENIED;
        return false;
    }
    BOOL ok = TerminateProcess(h, 1);
    if (ok) WaitForSingleObject(h, 1500);
    DWORD e = ok ? 0 : GetLastError();
    CloseHandle(h);
    if (error) *error = e;
    return ok != FALSE;
}

DWORD LaunchDetached(const std::wstring& executable, const std::wstring& arguments, const std::wstring& cwd,
                     DWORD* error, bool hidden, UniqueHandle* lifetime) {
    std::wstring cmd = QuoteArg(executable);
    if (!arguments.empty()) cmd += L" " + arguments;
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    if (hidden) {
        si.dwFlags = STARTF_USESHOWWINDOW;
        si.wShowWindow = SW_HIDE;
    }
    PROCESS_INFORMATION pi{};
    DWORD flags = CREATE_UNICODE_ENVIRONMENT | (hidden ? CREATE_NO_WINDOW : 0);
    BOOL ok = CreateProcessW(executable.c_str(), cmd.data(), nullptr, nullptr, FALSE, flags, nullptr,
                             cwd.empty() ? nullptr : cwd.c_str(), &si, &pi);
    if (!ok) {
        if (error) *error = GetLastError();
        return 0;
    }
    DWORD pid = pi.dwProcessId;
    CloseHandle(pi.hThread);
    if (lifetime) lifetime->Reset(pi.hProcess);
    else CloseHandle(pi.hProcess);
    return pid;
}

namespace {

// Minimal BSTR / VARIANT helpers so we do not depend on <comdef.h>.
struct Variant {
    VARIANT v;
    Variant() { VariantInit(&v); }
    ~Variant() { VariantClear(&v); }
    Variant(const Variant&) = delete;
    Variant& operator=(const Variant&) = delete;
    Variant(Variant&& o) noexcept : v(o.v) { VariantInit(&o.v); }
};

struct Bstr {
    BSTR b = nullptr;
    Bstr() = default;
    explicit Bstr(const std::wstring& s) : b(SysAllocStringLen(s.data(), static_cast<UINT>(s.size()))) {}
    ~Bstr() {
        if (b) SysFreeString(b);
    }
    Bstr(const Bstr&) = delete;
    Bstr& operator=(const Bstr&) = delete;
    Bstr(Bstr&& o) noexcept : b(std::exchange(o.b, nullptr)) {}
    Bstr& operator=(Bstr&& o) noexcept {
        if (this != &o) {
            if (b) SysFreeString(b);
            b = std::exchange(o.b, nullptr);
        }
        return *this;
    }
    BSTR get() const { return b; }
    BSTR* put() {
        if (b) SysFreeString(b);
        b = nullptr;
        return &b;
    }
};

struct TaskService {
    ComPtr<ITaskService> svc;
    ComPtr<ITaskFolder> root;
    ComPtr<ITaskDefinition> def;
    ComPtr<ITaskSettings> settings;
    ComPtr<IPrincipal> principal;
    ComPtr<IExecAction> exec;
    ComPtr<IRegisteredTask> registered;
    ComPtr<IRunningTask> running;
    Bstr account;
    std::wstring taskName;

    ~TaskService() {
        // Release in reverse order of acquisition.
        running.Reset();
        registered.Reset();
        exec.Reset();
        principal.Reset();
        settings.Reset();
        def.Reset();
        root.Reset();
        svc.Reset();
    }
};

}  // namespace

bool LaunchInSession(DWORD sessionId, const std::wstring& executable, const std::wstring& arguments,
                     const std::wstring& cwd, bool elevated, std::string* error, const std::wstring& purpose) {
    auto fail = [&](const std::string& what, HRESULT hr = S_OK) {
        if (error) {
            *error = what;
            if (hr != S_OK) *error += " (" + WideToUtf8(HResultText(hr)) + ")";
        }
        log::Error("launch-in-session: {}", what);
        return false;
    };
    if (sessionId == 0 || sessionId == 0xFFFFFFFF) return fail("session id is not usable");

    TaskService ts;
    ts.account = Bstr(CurrentUserName());
    if (!ts.account.get()) return fail("could not read the current user name");

    HRESULT hr = CoCreateInstance(CLSID_TaskScheduler, nullptr, CLSCTX_INPROC_SERVER, IID_ITaskService,
                                  reinterpret_cast<void**>(ts.svc.put()));
    if (FAILED(hr) || !ts.svc) return fail("Task Scheduler COM service is not available", hr);

    Variant empty1, empty2, empty3, empty4;
    hr = ts.svc->Connect(empty1.v, empty2.v, empty3.v, empty4.v);
    if (FAILED(hr)) return fail("Task Scheduler Connect failed", hr);

    hr = ts.svc->GetFolder(Bstr(L"\\").get(), ts.root.put());
    if (FAILED(hr) || !ts.root) return fail("could not open the Task Scheduler root folder", hr);

    hr = ts.svc->NewTask(0, ts.def.put());
    if (FAILED(hr) || !ts.def) return fail("could not create a task definition", hr);

    ComPtr<IRegistrationInfo> regInfo;
    if (SUCCEEDED(ts.def->get_RegistrationInfo(regInfo.put())) && regInfo) {
        regInfo->put_Author(Bstr(L"AstraDesk").get());
        std::wstring desc = purpose.empty()
                                ? L"Temporary: start " + executable + L" inside an AstraDesk seat (session " +
                                      std::to_wstring(sessionId) + L")."
                                : L"Temporary: " + purpose + L".";
        regInfo->put_Description(Bstr(desc).get());
    }

    hr = ts.def->get_Settings(ts.settings.put());
    if (FAILED(hr) || !ts.settings) return fail("could not get task settings", hr);
    ts.settings->put_Enabled(VARIANT_TRUE);
    ts.settings->put_Hidden(VARIANT_TRUE);
    ts.settings->put_AllowDemandStart(VARIANT_TRUE);
    ts.settings->put_DisallowStartIfOnBatteries(VARIANT_FALSE);
    ts.settings->put_StopIfGoingOnBatteries(VARIANT_FALSE);
    ts.settings->put_RunOnlyIfIdle(VARIANT_FALSE);
    ts.settings->put_MultipleInstances(TASK_INSTANCES_PARALLEL);
    ts.settings->put_ExecutionTimeLimit(Bstr(L"PT0S").get());

    hr = ts.def->get_Principal(ts.principal.put());
    if (FAILED(hr) || !ts.principal) return fail("could not get the task principal", hr);
    ts.principal->put_UserId(ts.account.get());
    ts.principal->put_LogonType(TASK_LOGON_INTERACTIVE_TOKEN);
    ts.principal->put_RunLevel(elevated ? TASK_RUNLEVEL_HIGHEST : TASK_RUNLEVEL_LUA);

    ComPtr<IActionCollection> actions;
    hr = ts.def->get_Actions(actions.put());
    if (FAILED(hr) || !actions) return fail("could not get the task actions", hr);
    ComPtr<IAction> action;
    hr = actions->Create(TASK_ACTION_EXEC, action.put());
    if (FAILED(hr) || !action) return fail("could not create an exec action", hr);
    hr = action.As(ts.exec);
    if (FAILED(hr) || !ts.exec) return fail("could not use the exec action", hr);
    ts.exec->put_Path(Bstr(executable).get());
    ts.exec->put_Arguments(Bstr(arguments).get());
    ts.exec->put_WorkingDirectory(Bstr(cwd).get());

    // A unique hidden task; deleted again as soon as the process has been started.
    ts.taskName = L"AstraDesk-SeatLaunch-" + Utf8ToWide(RandomHex(16));
    Bstr taskName(ts.taskName);
    // userId, password and sddl are VARIANTs; empty VARIANTs mean "use the defaults".
    hr = ts.root->RegisterTaskDefinition(taskName.get(), ts.def.Get(), TASK_CREATE, empty1.v, empty2.v,
                                         TASK_LOGON_INTERACTIVE_TOKEN, empty3.v, ts.registered.put());
    if (FAILED(hr) || !ts.registered) return fail("RegisterTaskDefinition failed", hr);

    ScopeExit cleanup([&] {
        if (ts.root) ts.root->DeleteTask(taskName.get(), 0);
    });

    // RunEx(params, flags, sessionId, user). Pass the task's "--" / empty user: a null BSTR
    // means "the user the task is registered for".
    hr = ts.registered->RunEx(empty4.v, TASK_RUN_USE_SESSION_ID, static_cast<LONG>(sessionId), nullptr,
                              ts.running.put());
    if (FAILED(hr) || !ts.running) return fail("RunEx into session failed", hr);

    log::Info("launched into session {}: {}", sessionId, WideToUtf8(executable + L" " + arguments));
    return true;
}

std::wstring ResolveExecutable(const std::wstring& name, const std::vector<std::wstring>& extraDirs) {
    if (name.empty()) return {};
    // Absolute or relative path with a separator: check directly.
    if (name.find(L'\\') != std::wstring::npos || name.find(L'/') != std::wstring::npos) {
        if (FileExists(name)) return name;
        return {};
    }
    // npm installs a POSIX launcher without an extension beside the Windows
    // shim. Prefer native programs across the full search path, then scripts.
    const auto path = GetEnvW(L"PATH");
    auto search = [&](const std::wstring& filename) -> std::wstring {
        wchar_t buf[32768]{};
        if (!path.empty()) {
            const DWORD n = SearchPathW(path.c_str(), filename.c_str(), nullptr,
                                        static_cast<DWORD>(std::size(buf)), buf, nullptr);
            if (n > 0 && n < std::size(buf) && FileExists(buf)) return std::wstring(buf, n);
        }
        for (const auto& dir : extraDirs) {
            if (dir.empty()) continue;
            auto candidate = std::filesystem::path(dir) / filename;
            if (FileExists(candidate.native())) return Paths::Absolute(candidate.native());
        }
        return {};
    };
    if (name.find(L'.') != std::wstring::npos) return search(name);
    for (auto ext : {L".exe", L".com", L".cmd", L".bat"}) {
        auto candidate = search(name + ext);
        if (!candidate.empty()) return candidate;
    }
    return {};
}

bool IsElevated() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return false;
    TOKEN_ELEVATION elev{};
    DWORD size = sizeof(elev);
    bool ok = GetTokenInformation(token, TokenElevation, &elev, size, &size) && elev.TokenIsElevated;
    CloseHandle(token);
    return ok;
}

std::wstring CurrentUserName() {
    wchar_t buf[512]{};
    ULONG size = static_cast<ULONG>(std::size(buf));
    if (GetUserNameExW(NameSamCompatible, buf, &size) && size > 0) return std::wstring(buf);
    DWORD n = 512;
    if (GetUserNameW(buf, &n)) return std::wstring(buf);
    return {};
}

bool IsInteractiveSession() {
    DWORD session = 0;
    if (!ProcessIdToSessionId(GetCurrentProcessId(), &session)) return false;
    return session != 0;
}

}  // namespace astra::proc
