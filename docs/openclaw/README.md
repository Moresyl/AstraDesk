# Desktop Readiness for OpenClaw

Ask whether an AstraDesk desktop is ready before you run a Windows UI test. This example exposes one local status query. It cannot start a desktop, take a screenshot or send input through AstraDesk.

## Set up a dedicated profile

Use [OpenClaw on the Windows host](https://docs.openclaw.ai/tools/mcp) with AstraDesk 0.5.1 or later. Run this in PowerShell 7 from the directory containing `AstraDesk.exe`. It prints a config fragment and leaves your files alone.

```powershell
$config = .\AstraDesk.exe --agent openclaw mcp-config generic --only astradesk_status --read-only | ConvertFrom-Json -ErrorAction Stop
if ($LASTEXITCODE -ne 0) { throw 'Failed to export the MCP profile.' }
$server = $config.mcpServers.astradesk
if (!$server.command -or !$server.args -or (@($server.command) + $server.args -match '\$\{')) {
    throw 'Check the executable path and arguments for missing values or placeholders.'
}
@{
    mcp = @{ servers = @{ astradesk = @{
        command = $server.command
        args = $server.args
        toolFilter = @{ include = @('astradesk_status') }
    } } }
    tools = @{ allow = @('astradesk__astradesk_status') }
} | ConvertTo-Json -Depth 8
```

1. Use a separate [OpenClaw workspace](https://docs.openclaw.ai/concepts/agent-workspace) and profile. Copy [SOUL.md](SOUL.md) into that empty workspace. Leave your existing agent's files intact.
2. Check the printed path. Add the two sections to the new profile's `openclaw.json`. The [tool allowlist](https://docs.openclaw.ai/gateway/config-tools/tool-policy) applies to the **whole profile**. Keep existing sandbox restrictions. If the tool is blocked, report the check as unavailable.
3. Check the agent's tool list before asking a question. Only `astradesk__astradesk_status` should be available. Use a trusted local model if account names or paths must stay on the PC. The model receives the raw status even when the reply omits those fields.

## Try it

| Ask | Expected reply |
| --- | --- |
| Is the desktop ready? | Offline if the app is closed. Unavailable if the app is open and the desktop is stopped. |
| Can I interact with a desktop while the host is locked? | Check the child desktop's availability separately from the parent lock. |
| Did my last job finish? | Unknown. This agent has no job history. |

## Verification

Tested the OpenClaw 2026.12.23 workspace loader and MCP runtime with released AstraDesk 0.5.1 and a local 0.5.2 build. Each run used an empty test profile. One tool remained connected across three backend restarts. All 42 status calls distinguished a stopped desktop from an offline app. No model, live desktop or gateway was used.

The [agent instructions](SOUL.md) guide the wording. The server arguments limit the actual operations. To remove this integration, retire the dedicated profile. Leave any running desktop open.

Created by [@Moresyl](https://github.com/Moresyl).
