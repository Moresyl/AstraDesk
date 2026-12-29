#pragma once

#include "core/common.h"
#include "core/json.h"

namespace astra {

Json MakeOk(Json result = Json::object());
Json MakeError(const std::string& error, const std::string& errorCode = {}, Json extra = Json::object());
bool IsOk(const Json& response);
std::string ErrorOf(const Json& response, const std::string& fallback = "request failed");

// A caller must have time to receive the actual outcome, including when
// the seat reports a timeout, cancellation or trailing captured output.
struct RequestTimeouts {
    int workMs;
    int seatMs;
    int clientMs;
};
RequestTimeouts TimeoutsFor(const Json& request);

/// Identity supplied by Windows for the connected pipe endpoint, never by JSON.
struct PipePeer {
    DWORD pid = 0;
    DWORD sessionId = 0;
    bool SameExecutable() const;
};

/// Newline-delimited UTF-8 JSON over a named pipe. One request object per line,
/// one response object per line, in order, on each connection. The pipe's DACL
/// admits only SYSTEM and the current user, and remote clients are rejected.
class PipeServer {
public:
    using Handler = std::function<Json(const Json&, PipePeer)>;

    PipeServer();
    ~PipeServer();
    PipeServer(const PipeServer&) = delete;
    PipeServer& operator=(const PipeServer&) = delete;

    bool Start(const std::wstring& pipeName, Handler handler, std::string* error = nullptr);
    void Stop();
    bool Running() const;
    const std::wstring& Name() const;

private:
    struct Impl;
    std::shared_ptr<Impl> impl_;
};

/// Short-lived JSON-line client. Every Call opens its own connection, so
/// concurrent requests are independent and a timed-out request is never replayed.
class PipeClient {
public:
    static Json Call(const std::wstring& pipeName, const Json& request, int timeoutMs = 30000,
                     PipePeer expected = {}, PipePeer* actual = nullptr);
    // Inspect a control pipe without forwarding a credential or command.
    // Keep lifetime open while sending further requests with the pinned peer.
    static Json ProbeControl(const std::string& channel, PipePeer& peer, UniqueHandle& lifetime, int timeoutMs = 2500);
    static Json CallControl(const std::string& channel, const Json& request, int timeoutMs);
    static Json CallOp(const std::wstring& pipeName, const std::string& op, Json args = Json::object(),
                       int timeoutMs = 30000);
    static std::optional<Json> TryCall(const std::wstring& pipeName, const Json& request, int timeoutMs = 1000);
    static bool IsAlive(const std::wstring& pipeName, int timeoutMs = 500);
    static bool WaitForPipe(const std::wstring& pipeName, int timeoutMs);
};

}  // namespace astra
