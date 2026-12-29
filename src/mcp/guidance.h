#pragma once

#include "core/json.h"

namespace astra::mcp {

// Local, immutable content. No pipe connection, file access or desktop activation.
Json AgentGuide(bool readOnly, bool zh, bool stateless = false, bool bridge = false);
Json GuideCatalog();
std::optional<Json> ReadGuide(const std::string& uri, bool readOnly, bool stateless = false);
Json PromptCatalog(bool readOnly);
std::optional<Json> GetPrompt(const Json& params, bool readOnly, bool stateless = false);

}  // namespace astra::mcp
