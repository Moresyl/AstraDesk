#pragma once

#include "core/common.h"
#include "core/json.h"

// Command-line front end. Every subcommand is a thin wrapper over the daemon's
// control pipe (see daemon/daemon.cpp HandleRequest) or a local helper.

namespace astra::cli {

/// Runs `args` (without argv[0]) and returns the process exit code.
int Run(const std::vector<std::wstring>& args);

/// Prints the usage text (bilingual, current language).
void PrintHelp();

}  // namespace astra::cli
