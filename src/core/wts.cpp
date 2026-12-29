#include "core/wts.h"

#include "core/log.h"

#include <wtsapi32.h>

namespace astra::wts {

std::optional<bool> ChildSessionsEnabled() {
    BOOL enabled = FALSE;
    if (!WTSIsChildSessionsEnabled(&enabled)) return std::nullopt;
    return enabled != FALSE;
}

bool IsChildSessionsEnabled() { return ChildSessionsEnabled().value_or(false); }

bool EnableChildSessions(bool enable) {
    return WTSEnableChildSessions(enable ? TRUE : FALSE) != FALSE;
}

ChildProbe ProbeChild() {
    ULONG id = 0;
    SetLastError(ERROR_SUCCESS);
    const bool success = WTSGetChildSessionId(&id) != FALSE;
    const DWORD error = success ? ERROR_SUCCESS : GetLastError();
    return ClassifyChild(success, id, CurrentSessionId(), error);
}

std::optional<DWORD> ChildSessionId() {
    const auto child = ProbeChild();
    if (child.state != ChildState::Present) return std::nullopt;
    return child.id;
}

bool SessionExists(DWORD sessionId) {
    LPWSTR buffer = nullptr;
    DWORD bytes = 0;
    if (!WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE, sessionId, WTSConnectState, &buffer, &bytes))
        return false;
    bool exists = bytes >= sizeof(WTS_CONNECTSTATE_CLASS);
    if (buffer) WTSFreeMemory(buffer);
    return exists;
}

DWORD CurrentSessionId() {
    DWORD id = 0;
    ProcessIdToSessionId(GetCurrentProcessId(), &id);
    return id;
}

std::optional<bool> SessionLocked(DWORD sessionId) {
    LPWSTR buffer = nullptr;
    DWORD bytes = 0;
    if (!WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE, sessionId, WTSSessionInfoEx, &buffer, &bytes))
        return std::nullopt;
    ScopeExit release([&] { WTSFreeMemory(buffer); });
    if (!buffer || bytes < sizeof(WTSINFOEXW)) return std::nullopt;
    auto* info = reinterpret_cast<const WTSINFOEXW*>(buffer);
    if (info->Level != 1 || info->Data.WTSInfoExLevel1.SessionId != sessionId) return std::nullopt;
    const LONG flags = info->Data.WTSInfoExLevel1.SessionFlags;
    if (flags == WTS_SESSIONSTATE_LOCK) return true;
    if (flags == WTS_SESSIONSTATE_UNLOCK) return false;
    return std::nullopt;
}

std::optional<bool> CurrentDesktopReceivesInput() {
    // GetThreadDesktop returns a borrowed handle. Never open or switch desktops.
    const HDESK desktop = GetThreadDesktop(GetCurrentThreadId());
    BOOL active = FALSE;
    DWORD size = 0;
    if (!desktop || !GetUserObjectInformationW(desktop, UOI_IO, &active, sizeof(active), &size))
        return std::nullopt;
    return active != FALSE;
}

std::vector<DWORD> SessionIds() {
    std::vector<DWORD> ids;
    PWTS_SESSION_INFOW info = nullptr;
    DWORD count = 0;
    if (!WTSEnumerateSessionsW(WTS_CURRENT_SERVER_HANDLE, 0, 1, &info, &count)) return ids;
    for (DWORD i = 0; i < count; ++i) ids.push_back(info[i].SessionId);
    if (info) WTSFreeMemory(info);
    return ids;
}

WTS_CONNECTSTATE_CLASS SessionState(DWORD sessionId, bool* ok) {
    if (ok) *ok = false;
    LPWSTR buffer = nullptr;
    DWORD bytes = 0;
    if (!WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE, sessionId, WTSConnectState, &buffer, &bytes))
        return WTSDown;
    WTS_CONNECTSTATE_CLASS state = WTSDown;
    if (bytes >= sizeof(state) && buffer) {
        state = *reinterpret_cast<const WTS_CONNECTSTATE_CLASS*>(buffer);
        if (ok) *ok = true;
    }
    if (buffer) WTSFreeMemory(buffer);
    return state;
}

std::wstring SessionStateName(WTS_CONNECTSTATE_CLASS state) {
    switch (state) {
        case WTSActive: return L"Active";
        case WTSConnected: return L"Connected";
        case WTSConnectQuery: return L"ConnectQuery";
        case WTSShadow: return L"Shadow";
        case WTSDisconnected: return L"Disconnected";
        case WTSIdle: return L"Idle";
        case WTSListen: return L"Listen";
        case WTSReset: return L"Reset";
        case WTSDown: return L"Down";
        case WTSInit: return L"Init";
        default: return L"Unknown";
    }
}

std::vector<DWORD> ProcessIdsInSession(DWORD sessionId) {
    std::vector<DWORD> pids;
    DWORD level = 1;
    PWTS_PROCESS_INFO_EXW info = nullptr;
    DWORD count = 0;
    if (!WTSEnumerateProcessesExW(WTS_CURRENT_SERVER_HANDLE, &level, sessionId, reinterpret_cast<LPWSTR*>(&info),
                                  &count))
        return pids;
    for (DWORD i = 0; i < count; ++i) pids.push_back(info[i].ProcessId);
    if (info) WTSFreeMemoryExW(WTSTypeProcessInfoLevel1, info, count);
    return pids;
}

int KillSessionProcesses(DWORD sessionId, DWORD excludePid) {
    if (ChildSessionId() != sessionId) return 0;
    DWORD self = GetCurrentProcessId();
    std::vector<DWORD> pids = ProcessIdsInSession(sessionId);
    int killed = 0;
    for (DWORD pid : pids) {
        if (pid == 0 || pid == 4 || pid == self || pid == excludePid) continue;
        HANDLE h = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, pid);
        if (!h) continue;
        DWORD current = 0;
        if (ProcessIdToSessionId(pid, &current) && current == sessionId &&
            ChildSessionId() == sessionId && TerminateProcess(h, 1)) {
            ++killed;
            WaitForSingleObject(h, 200);
        }
        CloseHandle(h);
    }
    return killed;
}

bool RequestLogoff(DWORD sessionId) {
    if (ChildSessionId() != sessionId) return false;
    if (WTSLogoffSession(WTS_CURRENT_SERVER_HANDLE, sessionId, FALSE)) return true;
    log::Warn("wts: logoff of session {} refused (error={})", sessionId, GetLastError());
    return false;
}

bool SessionGone(DWORD sessionId) {
    const auto child = ProbeChild();
    if (!sessionId || sessionId == MAXDWORD || child.id == sessionId) return false;
    // Require a successful listing that includes our own session. In particular
    // an empty result on access denied or service interruption proves nothing.
    const auto ids = SessionIds();
    const auto parent = CurrentSessionId();
    const bool parentListed = parent && std::find(ids.begin(), ids.end(), parent) != ids.end();
    const bool targetListed = std::find(ids.begin(), ids.end(), sessionId) != ids.end();
    DWORD error = ERROR_SUCCESS;
    if (child.state == ChildState::Unknown && parentListed && !targetListed) {
        // Some systems don't return the no-child sentinel after logoff.
        // In that case also require an explicit not-found for the original ID.
        LPWSTR buffer = nullptr;
        DWORD bytes = 0;
        SetLastError(ERROR_SUCCESS);
        if (!WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE, sessionId, WTSConnectState, &buffer, &bytes))
            error = GetLastError();
        if (buffer) WTSFreeMemory(buffer);
    }
    return ConfirmAbsence(child, sessionId, parentListed, targetListed, error);
}

}  // namespace astra::wts
