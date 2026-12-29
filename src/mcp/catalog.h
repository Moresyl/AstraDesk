#pragma once

#include "core/json.h"

#include <set>

namespace astra::mcp {

// Explicit subsets are closed. An observation-only subset always uses the
// read-only schemas, even when --read-only was omitted.
using ToolSelection = std::set<std::string>;
bool SelectTools(std::string_view csv, bool& readOnly, ToolSelection& tools);
bool ObservationTool(std::string_view name);
const Json& ToolCatalog(bool readOnly, bool stateless);
const Json* FindTool(std::string_view name, bool readOnly, bool stateless);

// Validate only the fixed JSON Schema vocabulary declared by our built-in tools.
// Never interpret a schema supplied at runtime.
std::string ArgumentError(const Json& tool, const Json& arguments, bool readOnly, bool stateless);

}  // namespace astra::mcp
