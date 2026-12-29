#include "mcp/mcp.h"
#include "mcp/bridge.h"
#include "mcp/catalog.h"
#include "mcp/session.h"

#include "core/console.h"

#include <set>

namespace astra::mcp {
namespace {

using Format = FunctionFormat;

struct Bridge {
    Format format = Format::Jsonl;
    State session;
    bool list = false;
    std::set<std::string> only;

    bool Allowed(const std::string& name) const {
        return (only.empty() || only.contains(name)) && FindTool(name, session.readOnly, false);
    }

    bool Parse(const std::vector<std::wstring>& args) {
        session.protocol = Protocol::Legacy;
        session.readOnly = true;
        session.bridge = true;
        session.agent = "bridge";
        bool formatSet = false;
        for (size_t i = 0; i < args.size(); ++i) {
            const auto& arg = args[i];
            if (arg == L"--list") list = true;
            else if (arg == L"--allow-write") session.readOnly = false;
            else if (arg == L"--auto-daemon") session.autoDaemon = true;
            else if (arg == L"--channel" || arg == L"--agent" || arg == L"--only") {
                if (++i == args.size() || args[i].empty() || args[i].starts_with(L"--")) return false;
                const auto value = WideToUtf8(args[i]);
                if (arg == L"--channel") session.channel = Paths::SanitizeChannel(value);
                else if (arg == L"--agent") session.agent = value;
                else {
                    size_t pos = 0;
                    for (;;) {
                        const auto end = value.find(',', pos);
                        only.insert(value.substr(pos, end - pos));
                        if (end == std::string::npos) break;
                        pos = end + 1;
                    }
                }
            } else {
                if (formatSet) return false;
                if (arg == L"responses") format = Format::Responses;
                else if (arg == L"chat") format = Format::Chat;
                else if (arg == L"ollama") format = Format::Ollama;
                else if (arg == L"claude") format = Format::Claude;
                else if (arg == L"gemini") format = Format::Gemini;
                else if (arg == L"jsonl") format = Format::Jsonl;
                else return false;
                formatSet = true;
            }
        }
        if (!formatSet || (session.readOnly && session.autoDaemon)) return false;
        for (const auto& name : only) if (!Allowed(name)) return false;
        return session.readOnly || Allowed("astradesk_lease");
    }

    Json Tools() const {
        Json result = Json::array();
        for (const auto& tool : ToolCatalog(session.readOnly, false).asArray()) {
            auto name = tool.str("name");
            if (!Allowed(name)) continue;
            auto schema = *tool.find("inputSchema");
            auto detail = tool.str("description");
            if (name == "astradesk_screenshot") {
                // All adapters can carry inline PNG and JPEG payloads.
                auto& props = schema["properties"];
                props.erase("path");
                props.erase("inline");
                props["format"]["enum"] = Json::array({"png", "jpeg"});
                detail = "Capture a PNG or JPEG inline. No file writes.";
            } else if (name == "astradesk_lease") {
                auto& props = schema["properties"];
                props.erase("agent");
                props.erase("token");
                props.erase("startSeat");
                detail = "Acquire before writes. Check granted. Renew before expiry. Release when done. "
                         "The local bridge keeps the token. Acquisition never starts the desktop.";
            }
            Json fn{{"name", name}, {"description", detail}};
            switch (format) {
                case Format::Responses:
                case Format::Chat:
                case Format::Ollama:
                    fn["parameters"] = std::move(schema);
                    if (format != Format::Ollama) fn["strict"] = false;  // Tool arguments may be optional.
                    if (format == Format::Responses) fn["type"] = "function";
                    else fn = Json{{"type", "function"}, {"function", std::move(fn)}};
                    break;
                case Format::Claude: fn["input_schema"] = std::move(schema); break;
                case Format::Gemini:
                    if (!schema["properties"].empty()) fn["parametersJsonSchema"] = std::move(schema);
                    break;
                case Format::Jsonl: fn["inputSchema"] = std::move(schema); break;
            }
            result.push(std::move(fn));
        }
        if (format == Format::Gemini)
            return Json::array({Json{{"functionDeclarations", std::move(result)}}});
        return result;
    }
};

struct Call {
    std::string id;
    std::string name;
    Json args;
};

bool ParseCall(Format format, const Json& input, Call& call) {
    if (!input.isObject()) return false;
    const Json* fn = &input;
    const char* key = "arguments";
    if (format == Format::Responses) {
        if (input.str("type") != "function_call") return false;
        call.id = input.str("call_id");
    } else if (format == Format::Gemini) {
        fn = input.find("functionCall");
        if (!fn || !fn->isObject()) return false;
        if (fn->contains("id") && fn->str("id").empty()) return false;
        call.id = fn->str("id");
        key = "args";
    } else {
        call.id = input.str("id");
        if (format == Format::Chat || format == Format::Ollama) {
            fn = input.find("function");
            if (!fn || !fn->isObject()) return false;
            if ((format == Format::Chat || input.contains("type")) && input.str("type") != "function") return false;
        } else if (format == Format::Claude) {
            if (input.str("type") != "tool_use") return false;
            key = "input";
        }
    }
    call.name = fn->str("name");
    if ((format != Format::Gemini && format != Format::Ollama && call.id.empty()) || call.id.size() > 512 ||
        call.id.find('\0') != std::string::npos || call.name.empty() || call.name.size() > 128 ||
        call.name.find('\0') != std::string::npos) return false;
    const auto* args = fn->find(key);
    if (format == Format::Chat || format == Format::Responses) {
        if (!args || !args->isString()) return false;
        auto parsed = Json::parse(args->asString());
        if (!parsed) return false;
        call.args = std::move(*parsed);
    } else if (args) call.args = *args;
    else if (format == Format::Gemini || format == Format::Jsonl) call.args = Json::object();
    else return false;
    return call.args.isObject();
}

}  // namespace

// Chat Completions and Ollama use textual tool messages. Return their images
// separately for the caller to add to a user message if authorized.
Json FunctionReply(FunctionFormat format, const std::string& id, const std::string& name, Json result) {
    Json body = std::move(result["structuredContent"]);
    const bool ok = !result.boolVal("isError") && body.isObject();
    if (!body.isObject()) body = MakeError("Tool returned no structured result", "tool_error");
    // Never forward the text fallback. It may contain a copy of a lease token.
    body.erase("token");
    Json output{{"ok", ok}};
    Json reply;
    Json images = Json::array();
    if (auto* content = result.find("content"); content && content->isArray()) {
        for (auto& item : content->asArray()) {
            if (item.str("type") != "image") continue;
            const auto mime = item.str("mimeType");
            if (mime != "image/png" && mime != "image/jpeg") continue;
            auto data = std::move(item["data"]);
            Json image;
            if (format == Format::Responses || format == Format::Chat) {
                auto url = "data:" + mime + ";base64," + data.asString();
                if (format == Format::Responses) {
                    image["type"] = "input_image";
                    image["image_url"] = std::move(url);
                    image["detail"] = "auto";
                } else {
                    image["type"] = "image_url";
                    image["image_url"]["url"] = std::move(url);
                }
            } else if (format == Format::Ollama) {
                image = std::move(data);
            } else if (format == Format::Claude) {
                image["type"] = "image";
                image["source"] = Json{{"type", "base64"}, {"media_type", mime}};
                image["source"]["data"] = std::move(data);
            } else if (format == Format::Gemini) {
                image["inlineData"]["mimeType"] = mime;
                image["inlineData"]["data"] = std::move(data);
            } else {
                image["mimeType"] = mime;
                image["data"] = std::move(data);
            }
            images.push(std::move(image));
        }
    }
    switch (format) {
        case Format::Ollama:
        case Format::Chat:
            reply = Json{{"role", "tool"}};
            if (format == Format::Ollama) reply["tool_name"] = name;
            else reply["tool_call_id"] = id;
            reply["content"] = body.dump();
            if (!images.empty()) output["images"] = std::move(images);
            break;
        case Format::Responses:
            reply = Json{{"type", "function_call_output"}, {"call_id", id}};
            if (images.empty()) reply["output"] = body.dump();
            else {
                auto& parts = images.asArray();
                parts.insert(parts.begin(), Json{{"type", "input_text"}, {"text", body.dump()}});
                reply["output"] = std::move(images);
            }
            break;
        case Format::Claude: {
            auto& parts = images.asArray();
            parts.insert(parts.begin(), Json{{"type", "text"}, {"text", body.dump()}});
            reply = Json{{"type", "tool_result"}, {"tool_use_id", id}, {"is_error", !ok}};
            reply["content"] = std::move(images);
            break;
        }
        case Format::Gemini: {
            auto& response = reply["functionResponse"];
            response["name"] = name;
            response["response"][ok ? "output" : "error"] = std::move(body);
            if (!id.empty()) response["id"] = id;
            if (!images.empty()) response["parts"] = std::move(images);
            break;
        }
        case Format::Jsonl:
            reply = Json{{"id", id}, {"name", name}};
            reply[ok ? "result" : "error"] = std::move(body);
            if (!images.empty()) reply["images"] = std::move(images);
            break;
    }
    output["reply"] = std::move(reply);
    return output;
}

namespace {

Json Dispatch(Bridge& bridge, const std::wstring& pipe, const std::string& line) {
    auto input = Json::parse(line);
    Call call;
    if (!input || !ParseCall(bridge.format, *input, call))
        return MakeError("Expected one complete function call", "invalid_call");
    const auto reject = [&](const char* code) {
        return FunctionReply(bridge.format, call.id, call.name, Json{{"isError", true},
            {"structuredContent", MakeError("Call rejected by the local bridge", code)}});
    };
    if (!bridge.Allowed(call.name)) return reject("tool_not_allowed");
    if (call.name == "astradesk_screenshot" && (call.args.contains("path") || call.args.contains("inline") ||
        call.args.str("format") == "bmp")) return reject("invalid_params");
    if (call.args.contains("agent") || call.args.contains("token") ||
        (call.name == "astradesk_lease" && call.args.contains("startSeat"))) return reject("invalid_params");
    const std::atomic<bool> cancelled{false};
    return FunctionReply(bridge.format, call.id, call.name, CallTool(call.name, call.args, bridge.session, pipe, cancelled));
}

}  // namespace

int RunBridge(const std::vector<std::wstring>& args) {
    SetEnvironmentVariableW(L"ASTRADESK_TOKEN", nullptr);
    Bridge bridge;
    if (!bridge.Parse(args)) {
        con::ErrLine("Usage: AstraDesk bridge responses|chat|ollama|claude|gemini|jsonl [--list] [--only NAME,NAME] "
                     "[--allow-write [--auto-daemon]] [--channel NAME] [--agent NAME]. "
                     "Writer allowlists must include astradesk_lease.");
        return 2;
    }
    if (bridge.list) {
        con::OutLine(bridge.Tools().dump());
        return 0;
    }
    const HRESULT co = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    ScopeExit uninit([&] { if (SUCCEEDED(co)) CoUninitialize(); });
    const auto pipe = Paths::ControlPipe(bridge.session.channel);
    for (;;) {
        bool oversized = false;
        auto line = con::ReadLine(8u << 20, oversized);
        if (!line) break;
        if (!oversized && line->find_first_not_of(" \r\t") == std::string::npos) continue;
        try {
            const auto response = oversized ? MakeError("Request exceeds 8 MiB", "oversize")
                                            : Dispatch(bridge, pipe, *line);
            con::OutLine(response.dump());
        } catch (const std::exception&) {
            con::OutLine(MakeError("Internal bridge error", "tool_error").dump());
        }
    }
    // The daemon's PID watchdog also covers unexpected process loss.
    if (!bridge.session.token.empty()) {
        const std::atomic<bool> cancelled{false};
        CallTool("astradesk_lease", Json{{"action", "release"}}, bridge.session, pipe, cancelled);
    }
    return 0;
}

}  // namespace astra::mcp
