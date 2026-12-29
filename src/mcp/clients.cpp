#include "mcp/clients.h"
#include "mcp/catalog.h"

#include "core/json.h"

namespace astra::mcp {

std::optional<std::string> ClientConfig(std::string_view target, const std::string& channel,
                                        const std::string& agent, bool asJson, bool readOnly, const std::string& only) {
    const auto* client = std::find_if(std::begin(kClients), std::end(kClients),
                                     [target](const auto& c) { return target == c.id; });
    if (client == std::end(kClients)) return std::nullopt;
    const auto exe = WideToUtf8(Paths::ExePath());
    const std::string name = agent.empty() ? client->id : agent;
    auto argv = Json::array({"mcp", "--channel", channel, "--state-dir", WideToUtf8(Paths::StateDir()),
                                  "--agent", name});
    if (!only.empty()) {
        ToolSelection selected;
        if (!SelectTools(only, readOnly, selected)) return std::nullopt;
        argv.push("--only");
        argv.push(only);
    }
    argv.push(readOnly ? "--read-only" : "--auto-daemon");
    Json item{{"command", exe}, {"args", argv}};
    std::string section = "mcpServers";
    switch (client->format) {
        case Client::Codex:
            // Windows paths and arguments are quoted as TOML basic strings.
            if (!asJson)
                return "[mcp_servers.astradesk]\ncommand = " + Json(exe).dump() + "\nargs = " + argv.dump();
            section = "mcp_servers";
            break;
        case Client::VsCode:
            section = "servers";
            item["type"] = "stdio";
            break;
        case Client::OpenCode: {
            section = "mcp";
            auto command = Json::array({exe});
            for (const auto& arg : argv.asArray()) command.push(arg);
            item = Json{{"type", "local"}, {"command", std::move(command)}, {"enabled", true}};
            break;
        }
        case Client::Dsh: {
            // DSH treats interpolation expressions as credential references,
            // even when they are quoted in YAML. Only emit literal arguments.
            const auto literal = [](const std::string& s) { return s.find("${") == std::string::npos; };
            if (!literal(exe)) return std::nullopt;
            for (const auto& arg : argv.asArray())
                if (!literal(arg.asString())) return std::nullopt;
            // A self-contained cordis.patch.yml overlay. JSON flow syntax keeps
            // Windows paths literal. Insert one row without replacing servers.
            item["serverName"] = "astradesk";
            item["transport"] = "stdio";
            Json row{{"id", "mcp-server-astradesk"}, {"name", "@deepseek-ai/dsh-mcp-manager/server"},
                     {"config", std::move(item)}};
            Json patch{{"insert", Json::array({std::move(row)})}};
            return Json::array({std::move(patch)}).dump(2);
        }
        case Client::Claude: item["type"] = "stdio"; break;
        case Client::Servers: break;
    }
    Json out = Json::object();
    out[section]["astradesk"] = std::move(item);
    return out.dump(2);
}

}  // namespace astra::mcp
