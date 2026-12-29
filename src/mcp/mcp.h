#pragma once

#include "core/common.h"

// Minimal stdio MCP (Model Context Protocol) server. JSON-RPC 2.0 messages, one per
// line on stdin/stdout, mapped onto the daemon's control pipe. Lets any MCP client
// (Codex, Claude, Cursor, ...) drive the AstraDesk seat with typed tools.

namespace astra::mcp {

int Run(const std::vector<std::wstring>& args);
int RunBridge(const std::vector<std::wstring>& args);

}  // namespace astra::mcp
