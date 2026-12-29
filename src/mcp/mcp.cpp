#include "mcp/mcp.h"
#include "mcp/catalog.h"
#include "mcp/session.h"
#include "mcp/guidance.h"

#include "core/console.h"
#include "core/i18n.h"
#include "core/json.h"
#include "core/log.h"
#include "core/pipe.h"
#include "core/process.h"
#include "core/preconditions.h"
#include "seat/launcher.h"

#include <atomic>
#include <deque>

namespace astra::mcp {

namespace {

// ------------------------------------------------------------------ server state

constexpr auto kRevision = "2026-07-28";
constexpr auto kVersionKey = "io.modelcontextprotocol/protocolVersion";
constexpr auto kClientCaps = "io.modelcontextprotocol/clientCapabilities";
constexpr auto kServerInfo = "io.modelcontextprotocol/serverInfo";

// A generated writer profile can be used immediately after a reboot. Only
// explicit acquisition/start may launch a hidden daemon. Probing and discovery
// stay passive. Never replay a write if the daemon dies during the request.
Json CallDaemon(State& state, const std::wstring& pipe, const Json& req, int timeoutMs) {
    if (!state.lifetime || WaitForSingleObject(state.lifetime.get(), 0) != WAIT_TIMEOUT) {
        state.lifetime.Reset();
        const auto op = req.str("op");
        const bool mayLaunch = state.autoDaemon &&
                (op == "seat.start" || (op == "lease" && req.str("action") == "acquire"));
        auto probe = [&] { return PipeClient::ProbeControl(state.channel, state.daemon, state.lifetime); };
        auto response = probe();
        if (response.str("errorCode") == "not_running") {
            if (!mayLaunch) {
                if (op == "status") {
                    Json summary{{"daemonRunning", false}, {"state", "offline"}, {"seatReady", false},
                                 {"desktopAvailable", false}, {"connected", false}, {"seatDesktop", "offline"},
                                 {"channel", state.channel}};
                    if (req.boolVal("probeCapture"))
                        summary["captureProbe"] = Json{{"ok", false}, {"errorCode", "not_running"}};
                    return MakeOk(std::move(summary));
                }
                if (op == "apps.status") return MakeOk(launcher::Status(false));
                if (op == "doctor") return MakeOk(precond::Run(state.channel).ToJson());
                return response;
            }
            const auto args = L"--hidden --channel " + proc::QuoteArg(Utf8ToWide(state.channel)) +
                              L" --state-dir " + proc::QuoteArg(Paths::StateDir());
            DWORD error = 0;
            if (!proc::LaunchDetached(Paths::ExePath(), args, Paths::ExeDir(), &error, true))
                return MakeError(WinErrorUtf8(error), "daemon_launch_failed");
            const auto end = NowMs() + state.startupMs;
            do {
                Sleep(40);
                response = probe();
            } while (response.str("errorCode") == "not_running" && NowMs() < end);
        }
        if (!IsOk(response)) return response;
        if (op == "status" && !req.boolVal("probeCapture")) return response;
    }
    return PipeClient::Call(pipe, req, timeoutMs, state.daemon);
}

// Copies `args` into a daemon request and applies the default agent/token.
Json ToRequest(const std::string& op, const Json& args, const State& state) {
    Json req = args.isObject() ? args : Json::object();
    req["op"] = op;
    if ((state.autoDaemon || state.bridge) && (op == "lease" || op == "seat.start") && !req.contains("prompt"))
        req["prompt"] = false;
    if (state.bridge || !state.only.empty()) {
        req["requireLease"] = true;
        if (op == "lease" && !req.contains("startSeat")) req["startSeat"] = false;
    }
    if (!req.contains("agent") || req.str("agent").empty()) req["agent"] = state.agent;
    if (state.Stateless()) {
        // No token, identity or protocol metadata is carried over between conversations.
        req["requireLease"] = true;
    } else if (!req.contains("token") || req.str("token").empty()) {
        if (state.agent == req.str("agent")) req["token"] = state.token;
    }
    return req;
}

std::string ErrorText(const Json& resp) {
    std::string msg = ErrorOf(resp, "request failed");
    if (const Json* code = resp.find("errorCode"); code && code->isString()) {
        msg += " [" + code->asString() + "]";
    }
    return msg;
}

Json TextContent(const std::string& text) {
    Json c = Json::object();
    c["type"] = "text";
    c["text"] = text;
    return c;
}

Json ToolResult(bool isError, Json content, const Json* structured = nullptr) {
    Json r = Json::object();
    r["content"] = std::move(content);
    if (isError) r["isError"] = true;
    if (structured && structured->isObject()) r["structuredContent"] = *structured;
    return r;
}

Json ToolResponse(const Json& resp) {
    const Json* res = resp.find("result");
    if (IsOk(resp)) {
        return ToolResult(false, Json::array({TextContent(res ? res->dump() : "{}")}), res);
    }
    Json content = Json::array({TextContent(ErrorText(resp))});
    if (res && res->isObject() && !res->empty()) content.push(TextContent(res->dump()));
    return ToolResult(true, std::move(content), &resp);
}

}  // namespace

Json ImageResponse(Json response, bool nested) {
    if (!IsOk(response)) return ToolResponse(response);
    auto* meta = response.find("result");
    auto* image = meta && nested ? meta->find("image") : meta;
    if (!image || !image->isObject()) return ToolResponse(MakeError("missing image metadata", "capture_failed"));
    Json data;
    if (auto* bytes = image->find("data")) {
        data = std::move(*bytes);
        image->erase("data");
    }
    auto content = Json::array({TextContent(meta->dump())});
    if (!data.asString().empty()) {
        Json block{{"type", "image"}, {"mimeType", image->str("mime", "image/png")}};
        block["data"] = std::move(data);
        content.push(std::move(block));
    }
    return ToolResult(false, std::move(content), meta);
}

// Runs one tool call against the daemon control pipe.
Json CallTool(const std::string& name, const Json& args, State& state, const std::wstring& pipe,
              const std::atomic<bool>& cancelled) {
    if (!state.Allows(name))
        return ToolResponse(MakeError("This tool is not enabled on this connection", "tool_not_allowed"));
    if (!state.only.empty() && name == "astradesk_lease" && args.boolVal("startSeat"))
        return ToolResponse(MakeError("Lease acquisition cannot start the seat here", "invalid_params"));
    if (state.readOnly) {
        const Json* inlineValue = args.find("inline");
        const bool writesFile = name == "astradesk_screenshot" &&
            (args.contains("path") || (inlineValue && (!inlineValue->isBool() || !inlineValue->asBool())));
        if (!ObservationTool(name) || writesFile)
            return ToolResponse(MakeError("This MCP connection is read-only", "read_only"));
    }
    const auto* tool = FindTool(name, state.readOnly, state.Stateless());
    if (!tool) return ToolResponse(MakeError("Unknown tool", "unknown_tool"));
    if (const auto issue = ArgumentError(*tool, args, state.readOnly, state.Stateless()); !issue.empty())
        return ToolResponse(MakeError(issue, "invalid_params"));
    if (name == "astradesk_guide") {
        const auto guide = AgentGuide(state.readOnly, args.str("lang") == "zh", state.Stateless(), state.bridge);
        return ToolResult(false, Json::array({TextContent(guide.str("text"))}), &guide);
    }
    // ---------------------------------------------------------------- lease (stateful)
    if (name == "astradesk_lease") {
        std::string action = args.str("action", "status");
        Json req = ToRequest("lease", args, state);
        req["action"] = action;
        if (action == "acquire") {
            req["clientPid"] = state.Stateless() ? 0 : static_cast<int64_t>(GetCurrentProcessId());
        }
        // Retry only a definitive negative grant. Never replay transport
        // failures or writes. Bound the time a cancelled waiter can linger.
        Json resp;
        const auto start = NowMs();
        const auto deadline = start + (action == "acquire" ? req.intVal("waitMs") : 0);
        for (;;) {
            const auto now = NowMs();
            if (action == "acquire")
                req["waitMs"] = now < deadline ? std::min<uint64_t>(deadline - now, 200) : 0;
            if (cancelled) return Json();
            resp = CallDaemon(state, pipe, req, action == "acquire" ? 150000 : 10000);
            auto* grant = resp.find("result");
            if (action != "acquire" || !IsOk(resp) || !grant || !grant->contains("granted")) break;
            const auto after = NowMs();
            (*grant)["waitedMs"] = after - start;
            if (grant->boolVal("granted") || after >= deadline) break;
        }
        if (!IsOk(resp)) return ToolResponse(resp);
        const Json* res = resp.find("result");
        if (!state.Stateless() && res) {
            if (action == "acquire" && res->boolVal("granted")) {
                state.agent = res->str("agent", state.agent);
                state.token = res->str("token", state.token);
            } else if (action == "release" && res->boolVal("released")) {
                state.token.clear();
            } else if (action == "renew" && res->contains("token")) {
                state.token = res->str("token", state.token);
            }
        }
        if (action == "acquire" && res && !res->boolVal("granted", true)) {
            return ToolResult(true, Json::array({TextContent(res->dump())}), res);
        }
        return ToolResponse(resp);
    }

    // ---------------------------------------------------------------- screenshot (image content)
    if (name == "astradesk_screenshot" || name == "astradesk_inspect") {
        const bool nested = name == "astradesk_inspect";
        Json req = ToRequest(nested ? "desktop.inspect" : "screenshot", args, state);
        if (!nested) req["inline"] = req.boolVal("inline", req.str("path").empty());
        return ImageResponse(CallDaemon(state, pipe, req, TimeoutsFor(req).clientMs), nested);
    }

    // ---------------------------------------------------------------- plain op mapping
    struct Map {
        const char* tool;
        const char* op;
    };
    static const Map kMap[] = {
        {"astradesk_status", "status"},
        {"astradesk_doctor", "doctor"},
        {"astradesk_start", "seat.start"},
        {"astradesk_stop", "seat.stop"},
        {"astradesk_reconnect", "seat.reconnect"},
        {"astradesk_signin", "seat.signin"},
        {"astradesk_show", "seat.show"},
        {"astradesk_hide", "seat.hide"},
        {"astradesk_language", "seat.language"},
        {"astradesk_quit", "quit"},
        {"astradesk_display_get", "display.get"},
        {"astradesk_display_set", "display.set"},
        {"astradesk_pixels", "pixels"},
        {"astradesk_click", "input.click"},
        {"astradesk_move", "input.move"},
        {"astradesk_mouse_down", "input.down"},
        {"astradesk_mouse_up", "input.up"},
        {"astradesk_drag", "input.drag"},
        {"astradesk_scroll", "input.scroll"},
        {"astradesk_type", "input.text"},
        {"astradesk_input_sequence", "input.sequence"},
        {"astradesk_key", "input.key"},
        {"astradesk_key_down", "input.keydown"},
        {"astradesk_key_up", "input.keyup"},
        {"astradesk_release_input", "input.release"},
        {"astradesk_windows", "desktop.windows"},
        {"astradesk_observe", "desktop.observe"},
        {"astradesk_elements", "desktop.elements"},
        {"astradesk_wait_element", "desktop.wait_element"},
        {"astradesk_element_action", "desktop.act"},
        {"astradesk_focus", "desktop.focus"},
        {"astradesk_window_action", "desktop.window"},
        {"astradesk_wait_window", "desktop.wait"},
        {"astradesk_run", "run"},
        {"astradesk_exec_start", "exec.start"},
        {"astradesk_exec_read", "exec.read"},
        {"astradesk_exec_list", "exec.list"},
        {"astradesk_exec_cancel", "exec.cancel"},
        {"astradesk_processes", "ps.list"},
        {"astradesk_kill_process", "ps.kill"},
        {"astradesk_launch_agent", "launch.agent"},
        {"astradesk_launch_codex", "launch.codex"},
        {"astradesk_launch_cua", "launch.cua"},
        {"astradesk_launch_app", "launch.app"},
        {"astradesk_apps", "apps.status"},
    };

    if (name == "astradesk_control") {
        Json req = ToRequest("seat.control", args, state);
        req["viewOnly"] = !args.boolVal("enabled", false);
        Json resp = CallDaemon(state, pipe, req, 15000);
        return ToolResponse(resp);
    }

    const Map* m = nullptr;
    for (const Map& e : kMap) {
        if (name == e.tool) {
            m = &e;
            break;
        }
    }
    if (!m) return ToolResult(true, Json::array({TextContent("Unknown tool: " + name)}));

    std::string op = m->op;
    if (op == "seat.stop" && args.boolVal("kill", false)) op = "seat.kill";
    Json req = ToRequest(op, args, state);

    return ToolResponse(CallDaemon(state, pipe, req, TimeoutsFor(req).clientMs));
}

namespace {

// ------------------------------------------------------------------ JSON-RPC

Json ErrorResponse(const Json& id, int code, const std::string& message) {
    Json err = Json::object();
    err["code"] = code;
    err["message"] = message;
    Json r = Json::object();
    r["jsonrpc"] = "2.0";
    r["id"] = id;
    r["error"] = std::move(err);
    return r;
}

Json OkResponse(const Json& id, Json result) {
    Json r = Json::object();
    r["jsonrpc"] = "2.0";
    r["id"] = id;
    r["result"] = std::move(result);
    return r;
}

Json Advertised(const State& state, Json result) {
    if (state.only.empty()) return result;
    result["capabilities"].erase("resources");
    result["capabilities"].erase("prompts");
    result["instructions"] = state.readOnly ? "Read-only. Only the listed tools are available. Images are inline." :
        state.Stateless() ? "Only listed tools are available. Acquire astradesk_lease before writing and pass agent "
                            "and token on each write, renewal and release. Acquisition never starts a seat." :
                            "Only listed tools are available. Acquire astradesk_lease before writing, renew it and "
                            "release when finished. Acquisition never starts a seat.";
    return result;
}

Json InitializeResult(const Json& params, bool readOnly) {
    std::string version = params.str("protocolVersion");
    if (version != "2024-11-05" && version != "2025-03-26" && version != "2025-06-18" && version != "2025-11-25")
        version = "2025-11-25";
    Json caps = Json::object();
    Json toolsCap = Json::object();
    toolsCap["listChanged"] = false;
    caps["tools"] = std::move(toolsCap);
    caps["resources"] = Json{{"subscribe", false}, {"listChanged", false}};
    caps["prompts"] = Json{{"listChanged", false}};
    Json info = Json::object();
    info["name"] = "astradesk";
    info["version"] = kVersionA;
    Json r = Json::object();
    r["protocolVersion"] = version;
    r["capabilities"] = std::move(caps);
    r["serverInfo"] = std::move(info);
    r["instructions"] = readOnly ?
        "Read-only connection. Use astradesk_status first. Screenshots are inline only. "
        "只读连接，仅可观察，截图不会写入文件。" :
        "Use astradesk_status to check the seat. Acquire astradesk_lease before shared work and renew it while "
        "active. Other clients cannot write while the lease is held. Use astradesk_screenshot and astradesk_observe "
        "to check results. Release the lease when finished. 先查看席位状态，协作时申请租约并定期续租，完成后释放。";
    return r;
}

Json Versions() {
    return Json::array({kRevision, "2025-11-25", "2025-06-18", "2025-03-26", "2024-11-05"});
}

Json Complete(Json result, std::string_view method = {}) {
    // The six cacheable 2026-07-28 methods require both hints. Catalog and
    // guidance vary by access mode and allowlist, so never share across callers.
    if (method == "server/discover" || method == "tools/list" || method == "prompts/list" ||
        method == "resources/list" || method == "resources/templates/list" || method == "resources/read") {
        result["ttlMs"] = 300000;
        result["cacheScope"] = "private";
    }
    result["resultType"] = "complete";
    result["_meta"] = Json{{kServerInfo, Json{{"name", "astradesk"}, {"version", kVersionA}}}};
    return result;
}

Json Discovery(bool readOnly) {
    return Json{{"supportedVersions", Versions()},
                {"capabilities", Json{{"tools", Json::object()}, {"resources", Json::object()}, {"prompts", Json::object()}}},
                {"instructions", readOnly
                    ? "Read-only connection. Begin with astradesk_status. Images are inline only."
                    : "Call astradesk_status first. Use astradesk_lease to acquire, explicitly pass its agent and token on "
                      "each write, renew and release. Do not share tokens across tasks. See astradesk_guide."}};
}

// One protocol and access mode per stdio process. Cache the immutable catalog
// and envelope and serialize only the validated JSON-RPC ID for each request.
std::string CatalogReply(const Json& id, const State& state) {
    static const std::string suffix = [&] {
        auto tools = Json{{"tools", ToolCatalog(state.readOnly, state.Stateless())}};
        if (!state.only.empty()) {
            auto& items = tools["tools"].asArray();
            std::erase_if(items, [&](const Json& item) { return !state.Allows(item.str("name")); });
            for (auto& item : items) {
                if (item.str("name") != "astradesk_lease") continue;
                item["inputSchema"]["properties"].erase("startSeat");
                item["description"] = "Acquire, renew or release the required single-writer lease. "
                                      "Acquisition never starts a desktop.";
            }
        }
        if (state.Stateless()) tools = Complete(std::move(tools), "tools/list");
        return ",\"result\":" + tools.dump() + "}\n";
    }();
    std::string line;
    line.reserve(suffix.size() + 64);
    line.append("{\"jsonrpc\":\"2.0\",\"id\":").append(id.dump()).append(suffix);
    return line;
}

// Keep stdin responsive to cancellation and ping while a tool waits on a pipe.
// Calls execute in order on a single worker, including all legacy token changes.
// The reader owns protocol negotiation, immutable metadata and non-tool methods.
class ToolQueue {
public:
    ToolQueue(State& state, const std::wstring& pipe) : state_(state), pipe_(pipe) {}
    ~ToolQueue() { Finish(); }

    Json Submit(const Json& id, const std::string& name, const Json& args, size_t bytes) {
        const std::string key = id.dump();
        std::lock_guard lock(mu_);
        if (current_ == key || std::any_of(pending_.begin(), pending_.end(),
                                          [&](const Task& t) { return t.key == key; }))
            return ErrorResponse(id, -32600, "Duplicate in-flight tool request id");
        if (pending_.size() >= 16 || queuedBytes_ + bytes > (16u << 20))
            return ErrorResponse(id, -32603, "Tool queue full");
        if (!worker_.joinable()) worker_ = std::jthread([this] { Run(); });
        pending_.push_back(Task{id, name, args, key, bytes});
        queuedBytes_ += bytes;
        cv_.notify_one();
        return Json();
    }

    void Cancel(const Json& id) {
        if (!id.isInt() && !id.isString()) return;
        const auto key = id.dump();
        std::lock_guard lock(mu_);
        if (current_ == key) {
            cancelled_ = true;
            return;
        }
        for (auto it = pending_.begin(); it != pending_.end(); ++it) {
            if (it->key == key) {
                queuedBytes_ -= it->bytes;
                pending_.erase(it);
                return;
            }
        }
    }

    void Finish() {
        if (!worker_.joinable()) return;
        {
            std::unique_lock lock(mu_);
            closing_ = true;
            cv_.notify_one();
            // A batch client can close stdin and keep reading its replies.
            // If both ends went away, cancel queued work and stop polling
            // for a lease. The two handles can close in either order.
            while (!finished_) {
                if (con::OutputPipeClosed()) {
                    pending_.clear();
                    queuedBytes_ = 0;
                    cancelled_ = true;
                    break;
                }
                cv_.wait_for(lock, std::chrono::milliseconds(100), [this] { return finished_; });
            }
        }
        worker_.join();
    }

private:
    struct Task {
        Json id;
        std::string name;
        Json args;
        std::string key;
        size_t bytes = 0;
    };

    // If a cancelled acquire just won the race, its caller will never receive
    // the token. Release that new grant only. A renewal belongs to its owner.
    void UndoGrant(const Task& task, const Json& result) {
        if (task.name != "astradesk_lease" || task.args.str("action") != "acquire") return;
        const auto* grant = result.find("structuredContent");
        if (!grant || !grant->boolVal("granted") || grant->boolVal("renewed") || grant->str("token").empty()) return;
        const Json release{{"op", "lease"}, {"action", "release"}, {"agent", grant->str("agent")},
                           {"token", grant->str("token")}};
        CallDaemon(state_, pipe_, release, 3000);
        if (!state_.Stateless() && state_.token == grant->str("token")) state_.token.clear();
    }

    void Run() {
        const HRESULT co = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        ScopeExit uninit([&] { if (SUCCEEDED(co)) CoUninitialize(); });
        for (;;) {
            Task task;
            {
                std::unique_lock lock(mu_);
                cv_.wait(lock, [&] { return closing_ || !pending_.empty(); });
                if (pending_.empty()) {
                    finished_ = true;
                    cv_.notify_one();
                    break;
                }
                task = std::move(pending_.front());
                pending_.pop_front();
                queuedBytes_ -= task.bytes;
                current_ = task.key;
                cancelled_ = false;
            }
            Json result;
            try {
                if (!cancelled_) result = CallTool(task.name, task.args, state_, pipe_, cancelled_);
            } catch (const std::exception&) {
                log::Error("mcp: unhandled tool exception");
                result = ToolResult(true, Json::array({TextContent("Internal tool error")}));
            }
            if (!cancelled_ && state_.Stateless()) result = Complete(std::move(result));
            auto response = OkResponse(task.id, std::move(result));
            std::string line;
            if (!cancelled_) {
                line = response.dump();
                line.push_back('\n');
            }
            bool cancelled = false;
            {
                std::lock_guard lock(mu_);
                cancelled = cancelled_;
                current_.clear();
            }
            if (cancelled || !con::Write(con::Stream::Out, line)) UndoGrant(task, *response.find("result"));
        }
    }

    State& state_;
    const std::wstring& pipe_;
    std::mutex mu_;
    std::condition_variable cv_;
    std::deque<Task> pending_;
    size_t queuedBytes_ = 0;
    std::string current_;
    std::atomic<bool> cancelled_{false};
    bool closing_ = false;
    bool finished_ = false;
    std::jthread worker_;
};

Json HandleMessage(const Json& msg, State& state, ToolQueue& calls, size_t bytes) {
    const auto method = msg.str("method");
    const Json* idPtr = msg.find("id");
    if (!msg.isObject() || msg.str("jsonrpc") != "2.0" || method.empty() ||
        (idPtr && !idPtr->isString() && !idPtr->isInt()))
        return ErrorResponse(Json(), -32600, "Invalid Request");
    if (!idPtr && method == "notifications/cancelled") {
        const auto* fields = msg.find("params");
        if (const auto* request = fields ? fields->find("requestId") : nullptr) calls.Cancel(*request);
        return Json();
    }
    // Notifications must never cause actions such as tools/call, even when mislabeled.
    if (!idPtr || method.starts_with("notifications/")) return Json();
    const Json& id = *idPtr;
    const Json* paramsPtr = msg.find("params");
    if (paramsPtr && !paramsPtr->isObject()) return ErrorResponse(id, -32602, "Expected object params");
    static const Json empty = Json::object();
    const Json& params = paramsPtr ? *paramsPtr : empty;

    const auto* meta = params.find("_meta");
    if (meta && !meta->isObject()) return ErrorResponse(id, -32602, "Expected object metadata");
    const bool supplied = meta && (meta->contains(kVersionKey) || meta->contains(kClientCaps));
    if (method == "initialize" && !supplied && state.protocol == Protocol::Opening) {
        state.protocol = Protocol::Legacy;
        return OkResponse(id, Advertised(state, InitializeResult(params, state.readOnly)));
    }
    if (state.protocol != Protocol::Legacy || supplied || method == "server/discover") {
        const auto* caps = meta ? meta->find(kClientCaps) : nullptr;
        if (!meta || meta->str(kVersionKey).empty() || !caps || !caps->isObject())
            return ErrorResponse(id, -32602, "Expected per-request protocolVersion and clientCapabilities");
        if (meta->str(kVersionKey) != kRevision) {
            auto error = ErrorResponse(id, -32022, "Unsupported protocol version");
            error["error"]["data"] = Json{{"requested", meta->str(kVersionKey)}, {"supported", Versions()}};
            return error;
        }
        if (state.protocol == Protocol::Legacy)
            return ErrorResponse(id, -32600, "Use a separate stdio process for stateless requests");
        if (state.protocol == Protocol::Opening) {
            state.protocol = Protocol::Stateless;
            state.token.clear();
        }
    }
    const auto ok = [&](Json result) {
        if (state.Stateless()) result = Complete(std::move(result), method);
        return OkResponse(id, std::move(result));
    };
    if (method == "server/discover") return ok(Advertised(state, Discovery(state.readOnly)));
    if (method == "ping") return ok(Json::object());
    if (method == "tools/list") {
        con::Out(CatalogReply(id, state));
        return Json();
    }
    if (!state.only.empty() && (method.starts_with("resources/") || method.starts_with("prompts/")))
        return ErrorResponse(id, -32601, "Only tools are enabled on this connection");
    if (method == "resources/list") return ok(GuideCatalog());
    if (method == "resources/read") {
        if (params.str("uri").empty()) return ErrorResponse(id, -32602, "Expected a resource URI");
        const auto guide = ReadGuide(params.str("uri"), state.readOnly, state.Stateless());
        return guide ? ok(*guide) : ErrorResponse(id, state.Stateless() ? -32602 : -32002, "Resource not found");
    }
    if (method == "resources/templates/list") return ok(Json{{"resourceTemplates", Json::array()}});
    if (method == "prompts/list") return ok(PromptCatalog(state.readOnly));
    if (method == "prompts/get") {
        const auto prompt = GetPrompt(params, state.readOnly, state.Stateless());
        return prompt ? ok(*prompt) : ErrorResponse(id, -32602, "Unknown prompt or invalid arguments");
    }
    if (method == "tools/call") {
        const std::string name = params.str("name");
        if (name.empty()) return ErrorResponse(id, -32602, "Missing tool name");
        if (state.Stateless() && (!state.Allows(name) || !FindTool(name, state.readOnly, true)))
            return ErrorResponse(id, -32602, "Unknown tool");
        const Json* argsPtr = params.find("arguments");
        if (argsPtr && !argsPtr->isObject()) return ErrorResponse(id, -32602, "Expected object arguments");
        const Json& args = argsPtr ? *argsPtr : empty;
        return calls.Submit(id, name, args, bytes);
    }
    if (method == "shutdown" && !state.Stateless()) {
        // Complete queued calls before sending the final legacy response.
        calls.Finish();
        return ok(Json::object());
    }
    return ErrorResponse(id, -32601, "Method not found: " + method);
}

bool ParseArgs(const std::vector<std::wstring>& args, State& state) {
    std::optional<std::string> only;
    for (size_t i = 0; i < args.size(); ++i) {
        const std::wstring& a = args[i];
        std::wstring v;
        auto take = [&](const std::wstring& name, std::wstring& out) {
            if (a == name && i + 1 < args.size() && !args[i + 1].starts_with(L"--")) {
                out = args[++i];
                return true;
            }
            const std::wstring prefix = name + L"=";
            if (a.rfind(prefix, 0) == 0) {
                out = a.substr(prefix.size());
                return true;
            }
            return false;
        };
        if (a == L"--read-only") state.readOnly = true;
        else if (a == L"--auto-daemon") state.autoDaemon = true;
        else if (take(L"--channel", v)) state.channel = Paths::SanitizeChannel(WideToUtf8(v));
        else if (take(L"--only", v)) {
            if (only) return false;
            only = WideToUtf8(v);
        } else if (take(L"--agent", v)) state.agent = WideToUtf8(v);
        else if (take(L"--token", v)) state.token = WideToUtf8(v);
        else if (take(L"--timeout", v)) {
            try {
                state.startupMs = std::clamp(std::stoi(v), 1000, 600000);
            } catch (...) {
                return false;
            }
        } else return false;
    }
    return !only || SelectTools(*only, state.readOnly, state.only);
}

}  // namespace

int Run(const std::vector<std::wstring>& args) {
    State state;
    state.token = WideToUtf8(GetEnvW(L"ASTRADESK_TOKEN"));
    SetEnvironmentVariableW(L"ASTRADESK_TOKEN", nullptr);
    if (!ParseArgs(args, state) || (state.readOnly && state.autoDaemon)) {
        // Never start a writer if a caller misspells a mode flag.
        con::ErrLine("Invalid MCP options. Use mcp [--channel NAME] [--agent NAME] [--read-only | --auto-daemon] "
                     "[--only NAME,NAME]. Writer subsets must include astradesk_lease.");
        return 2;
    }
    if (state.readOnly) state.token.clear();

    const std::wstring pipe = Paths::ControlPipe(state.channel);
    ToolQueue calls(state, pipe);
    log::Info("mcp: serving on stdio (channel {}, agent {})", state.channel, state.agent);

    for (;;) {
        bool oversized = false;
        auto line = con::ReadLine(8u << 20, oversized);
        if (!line) break;
        if (oversized) {
            con::OutLine(ErrorResponse(Json(), -32600, "Request exceeds 8 MiB").dump());
            continue;
        }
        if (line->find_first_not_of(" \r\t") == std::string::npos) continue;
        std::string parseError;
        auto msg = Json::parse(*line, &parseError);
        Json response = msg ? HandleMessage(*msg, state, calls, line->size())
                            : ErrorResponse(Json(), -32700, "Parse error: " + parseError);
        if (response.isNull()) continue;
        auto encoded = response.dump();
        encoded.push_back('\n');
        con::Out(encoded);
        if (msg && msg->str("method") == "shutdown" && !response.contains("error")) break;
    }
    calls.Finish();
    log::Info("mcp: stdin closed, exiting");
    return 0;
}

}  // namespace astra::mcp
