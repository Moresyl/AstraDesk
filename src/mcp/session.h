#pragma once

#include "core/pipe.h"
#include "mcp/catalog.h"

#include <atomic>

namespace astra::mcp {

enum class Protocol { Opening, Legacy, Stateless };

struct State {
    Protocol protocol = Protocol::Opening;
    bool Stateless() const { return protocol == Protocol::Stateless; }
    bool readOnly = false;
    bool autoDaemon = false;
    bool bridge = false;  // local function callers never receive or supply a lease token
    ToolSelection only;
    bool Allows(const std::string& name) const { return only.empty() || only.contains(name); }
    int startupMs = 10000;
    std::string channel = "main";
    PipePeer daemon;
    UniqueHandle lifetime;
    std::string agent = "mcp";
    std::string token;  // this server's lease token, remembered across calls
};

// Keep binary image data out of both text and structured metadata.
Json ImageResponse(Json response, bool nested);

// Single-threaded per connection. All adapters use the same validation, lease
// checks, seat dispatch, timeouts, and typed content as tools/call.
Json CallTool(const std::string& name, const Json& args, State& state, const std::wstring& pipe,
              const std::atomic<bool>& cancelled);

}  // namespace astra::mcp
