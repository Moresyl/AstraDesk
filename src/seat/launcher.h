#pragma once

#include "core/common.h"
#include "core/json.h"

// All launches run inside the seat. Discovery can also run offline without starting it.
namespace astra::launcher {

struct AgentSpec {
    const char* id;
    const char* label;
    const wchar_t* executable;
};

inline constexpr AgentSpec kAgents[] = {
    {"codex", "Codex", L"codex"},
    {"claude", "Claude Code", L"claude"},
    {"cua", "Cua Driver", L"cua-driver"},
    {"gemini", "Gemini CLI", L"gemini"},
    {"opencode", "OpenCode", L"opencode"},
    {"copilot", "GitHub Copilot CLI", L"copilot"},
    {"aider", "Aider", L"aider"},
    {"qwen", "Qwen Code", L"qwen"},
    {"goose", "Goose", L"goose"},
    {"cursor-agent", "Cursor Agent", L"cursor-agent"},
    {"crush", "Crush", L"crush"},
    {"kimi", "Kimi CLI", L"kimi"},
};

const AgentSpec* FindAgent(std::string_view id);

/// Convert either argv or a legacy raw args string into a Windows command line.
std::optional<std::wstring> BuildArguments(const Json& request);

struct LaunchResult {
    bool ok = false;
    bool already = false;
    DWORD pid = 0;
    std::string name;
    std::string error;
    Json ToJson() const;
};

LaunchResult LaunchAgent(std::string_view id, const std::wstring& cwd, const std::wstring& extraArgs = {});
LaunchResult LaunchApp(const std::wstring& path, const std::wstring& args, const std::wstring& cwd);

/// With no active seat, discover installations without inspecting host processes.
Json Status(bool includeRunning = true);

struct Command {
    std::wstring executable;
    std::wstring arguments;
    bool useTerminal = false;
};

/// Resolve a native program, known npm shim, or batch file without executing it.
Command PrepareCommand(const std::wstring& path, const std::wstring& args, std::string* error);

/// Finds Windows Terminal (wt.exe) if installed.
std::wstring FindTerminal();

}  // namespace astra::launcher
