#pragma once

#include "core/common.h"

// The seat host runs inside the child session (launched via Task Scheduler with
// TASK_RUN_USE_SESSION_ID). It serves the seat pipe: screen capture, synthetic input,
// process/exec control, desktop observation and one-click launches.
namespace astra::seat {

/// Runs until a "shutdown" request or until the daemon process exits.
/// Returns the process exit code.
int RunSeatHost(const std::string& channel, DWORD daemonPid);

}  // namespace astra::seat
