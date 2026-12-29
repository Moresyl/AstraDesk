#pragma once

#include "core/common.h"
#include "core/json.h"

namespace astra::proc {

std::wstring QuoteArg(const std::wstring& s);

struct CaptureResult {
    bool started = false;
    bool timedOut = false;
    bool truncated = false;
    bool cancelled = false;
    DWORD exitCode = 0;
    std::string output;  // stdout, UTF-8 (sanitized)
    std::string error;   // stderr, UTF-8 (sanitized)
    std::string spawnError;
    uint64_t elapsedMs = 0;
};

// Single-owner process and capture pipes. A job object covers the process tree
// whenever the enclosing Windows job permits nesting.
class CapturedChild {
public:
    using Sink = std::function<void(bool isError, std::string_view bytes)>;
    CapturedChild() = default;
    CapturedChild(const CapturedChild&) = delete;
    CapturedChild& operator=(const CapturedChild&) = delete;
    ~CapturedChild();
    bool Start(const std::wstring& commandLine, const std::wstring& cwd, bool breakaway,
               std::string* error, bool useJob = true, std::wstring desktop = {});
    CaptureResult Wait(uint32_t timeoutMs, std::stop_token stop, const Sink& sink);
    DWORD Pid() const { return pid_; }
    bool HasJob() const { return static_cast<bool>(job_); }

private:
    void Terminate();
    UniqueHandle process_, job_, out_, err_;
    DWORD pid_ = 0;
    uint64_t started_ = 0;
};

std::wstring ShellCommand(const std::wstring& command);

/// Runs a command line and captures bounded stdout/stderr.
CaptureResult RunCapture(const std::wstring& commandLine, const std::wstring& cwd, uint32_t timeoutMs = 60000,
                         bool breakaway = false);

/// Runs `cmd.exe /d /s /c <command>` and captures its output.
CaptureResult RunShell(const std::wstring& command, const std::wstring& cwd, uint32_t timeoutMs = 60000);

struct ProcessInfo {
    DWORD pid = 0;
    DWORD sessionId = 0;
    DWORD parentPid = 0;
    uint64_t workingSetBytes = 0;
    std::wstring name;
};

std::vector<ProcessInfo> ListProcesses(std::optional<DWORD> sessionId = std::nullopt);

struct ProcessEntry {
    DWORD pid = 0;
    std::wstring name;
    uint64_t workingSetBytes = 0;
    std::wstring user;
};

/// Lists processes in one session with their owning user, sorted by name.
std::vector<ProcessEntry> ListSessionProcesses(DWORD sessionId);

bool KillProcess(DWORD pid, DWORD* error = nullptr);

/// Starts a program detached in the current session. Returns the pid, or 0 on failure.
DWORD LaunchDetached(const std::wstring& executable, const std::wstring& arguments, const std::wstring& cwd,
                     DWORD* error = nullptr, bool hidden = false, UniqueHandle* lifetime = nullptr);

/// Starts the first process inside another session via Task Scheduler COM (RunEx with
/// TASK_RUN_USE_SESSION_ID), as the current interactive user with no extra rights.
bool LaunchInSession(DWORD sessionId, const std::wstring& executable, const std::wstring& arguments,
                     const std::wstring& cwd, bool elevated, std::string* error = nullptr,
                     const std::wstring& purpose = {});

/// Finds an executable on PATH, also checking well-known install locations. Returns the full path.
std::wstring ResolveExecutable(const std::wstring& name, const std::vector<std::wstring>& extraDirs = {});

/// Queries whether the current process has an elevated token.
bool IsElevated();

/// The current user's name as DOMAIN\User (or the raw SID string as a fallback).
std::wstring CurrentUserName();

/// Whether the current process runs with an interactive desktop session (not a service).
bool IsInteractiveSession();

}  // namespace astra::proc
