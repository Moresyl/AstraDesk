#pragma once

#include "core/common.h"

namespace astra::mcp {
struct Client {
    const char* id;
    const wchar_t* label;
    enum Format { Codex, Servers, Claude, VsCode, OpenCode, Dsh } format;
};

inline constexpr Client kClients[] = {
    {"codex", L"Codex\tTOML", Client::Codex},
    {"claude", L"Claude Code\tJSON", Client::Claude},
    {"cursor", L"Cursor\tJSON", Client::Servers},
    {"gemini", L"Gemini CLI\tJSON", Client::Servers},
    {"windsurf", L"Windsurf\tJSON", Client::Servers},
    {"vscode", L"VS Code\tJSON", Client::VsCode},
    {"opencode", L"OpenCode\tJSON", Client::OpenCode},
    {"qwen", L"Qwen Code\tJSON", Client::Servers},
    {"dsh", L"DeepSeek Harness\tYAML", Client::Dsh},
    {"generic", L"MCP · mcpServers\tJSON", Client::Servers},
};

// The UI profile can operate a desktop without publishing lifecycle teardown,
// shell execution, process termination or credential-prompt tools.
inline constexpr char kDesktopTools[] =
    "astradesk_status,astradesk_guide,astradesk_doctor,astradesk_lease,astradesk_start,astradesk_reconnect,"
    "astradesk_display_get,astradesk_display_set,astradesk_screenshot,astradesk_pixels,astradesk_click,"
    "astradesk_move,astradesk_drag,astradesk_scroll,astradesk_input_sequence,astradesk_type,astradesk_key,"
    "astradesk_key_down,astradesk_key_up,astradesk_release_input,astradesk_windows,astradesk_observe,"
    "astradesk_elements,astradesk_inspect,astradesk_wait_element,astradesk_element_action,astradesk_focus,"
    "astradesk_window_action,astradesk_wait_window,astradesk_processes,astradesk_launch_agent,astradesk_apps";

// Generate a snippet for this installation. Does not read tokens or edit any profile.
std::optional<std::string> ClientConfig(std::string_view target, const std::string& channel,
                                        const std::string& agent = {}, bool asJson = false, bool readOnly = false,
                                        const std::string& only = {});
}  // namespace astra::mcp
