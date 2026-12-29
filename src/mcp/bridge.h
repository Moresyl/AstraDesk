#pragma once

#include "core/json.h"

namespace astra::mcp {

enum class FunctionFormat { Responses, Chat, Ollama, Claude, Gemini, Jsonl };

// Translate MCP content into a single, correlated function result. Does not
// perform I/O or pass local lease tokens into the caller's conversation.
Json FunctionReply(FunctionFormat format, const std::string& id, const std::string& name, Json result);

}  // namespace astra::mcp
