#pragma once

#include "core/common.h"

#include <wtsapi32.h>

namespace astra::wts {

std::optional<bool> ChildSessionsEnabled();
bool IsChildSessionsEnabled();
bool EnableChildSessions(bool enable);

enum class ChildState { Unknown, Empty, Present };
struct ChildProbe {
    ChildState state;
    DWORD id;
};

// Windows 11 can also return FALSE + ERROR_NOT_FOUND while writing the
// documented no-child sentinel. Never forward that value as a WTS session ID.
constexpr ChildProbe ClassifyChild(bool success, DWORD id, DWORD current, DWORD error = ERROR_SUCCESS) {
    if (!current || current == MAXDWORD || !id || id == current) return {ChildState::Unknown, 0};
    if (id == MAXDWORD && (success || error == ERROR_NOT_FOUND)) return {ChildState::Empty, 0};
    if (!success) return {ChildState::Unknown, 0};
    return {ChildState::Present, id};
}
ChildProbe ProbeChild();

/// The active child session, if Windows has one.
std::optional<DWORD> ChildSessionId();

bool SessionExists(DWORD sessionId);
DWORD CurrentSessionId();
std::optional<bool> SessionLocked(DWORD sessionId);
// Checks this thread's desktop in its own session. A locked parent session
// must not be used to infer the input desktop in the child.
std::optional<bool> CurrentDesktopReceivesInput();
std::vector<DWORD> SessionIds();
WTS_CONNECTSTATE_CLASS SessionState(DWORD sessionId, bool* ok = nullptr);
std::wstring SessionStateName(WTS_CONNECTSTATE_CLASS state);

// Require two independent observations of the target's absence. A generic
// query failure, RDP disconnect or a closed pipe cannot establish this.
constexpr bool ConfirmAbsence(ChildProbe child, DWORD target, bool parentListed,
                              bool targetListed, DWORD lookupError) {
    if (!target || target == MAXDWORD || child.id == target || !parentListed || targetListed) return false;
    return child.state != ChildState::Unknown || lookupError == ERROR_CTX_WINSTATION_NOT_FOUND ||
           lookupError == ERROR_NOT_FOUND;
}
bool RequestLogoff(DWORD sessionId);
bool SessionGone(DWORD sessionId);

/// Terminates every process in the session (except pid 0/4, the caller and excludePid).
int KillSessionProcesses(DWORD sessionId, DWORD excludePid = 0);

std::vector<DWORD> ProcessIdsInSession(DWORD sessionId);

}  // namespace astra::wts
