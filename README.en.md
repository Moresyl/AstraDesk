<div align="center">

<img src="docs/images/icon.png" width="76" alt="">

# AstraDesk

**Give your AI agent a separate Windows desktop. Keep your mouse and keyboard.**

[简体中文](README.md) · English

[![Indexed on TensorBlock MCP Index](https://mcp-index.tensorblock.co/v1/servers/github-moresyl-astradesk-00cd6c14/badge.svg)](https://www.tensorblock.co/mcp/servers/github-moresyl-astradesk-00cd6c14)

[**Download for Windows x64**](https://github.com/Moresyl/AstraDesk/releases/latest) · [MCP guide in Chinese](docs/MCP.md) · [MIT license](LICENSE)

<img src="docs/images/home-en.png" width="900" alt="AstraDesk home screen with desktop controls and quick start guide">

</div>

AstraDesk runs a local MCP server. Codex, Claude Code and other MCP clients can inspect windows, read UI Automation controls and interact with apps in a Windows child session while you work on your main desktop.

## Try it

1. Install the EXE or MSI from [Releases](https://github.com/Moresyl/AstraDesk/releases/latest). Check **Diagnostics**, then select **Desktop → Start desktop**.
2. In **MCP connections**, select **Read only** and click your client to copy its configuration. Merge it into your existing MCP settings and reload the client.
3. Ask your agent to check the connection.

> Call only `astradesk_status`. Tell me whether `desktopAvailable` is true. Do not take screenshots or interact with apps.

<details>
<summary>Claude Code quick setup · status only</summary>

Open AstraDesk and run this once in PowerShell from your project directory. Skip this step if you already configured Claude Code through the app.

```powershell
claude mcp add --scope local --transport stdio astradesk -- "$env:LOCALAPPDATA\Programs\AstraDesk\app\AstraDesk.exe" mcp --read-only --only astradesk_status
```

Adjust the path if you used a custom install folder. Restart Claude Code to load this local MCP server with only `astradesk_status` enabled.

</details>

To check a button or menu without sharing screenshots, use the [read-only inspection skill](skills/astradesk-inspect/SKILL.md). For status checks, see [DeepSeek Harness](docs/DSH.md), [OpenClaw](docs/openclaw/README.md) or the [DeepChat, Python and Java examples](docs/STATUS-CLIENTS.md).

<div align="center">
<img src="docs/images/mcp-read-en.png" width="41%" alt="MCP clients with read-only permissions selected">
<img src="docs/images/settings-en.png" width="41%" alt="Desktop preferences and automatic updates">
</div>

Switch to **Desktop control** and copy the new configuration when you want a trusted client to interact with apps. Click **View only** to take control yourself, then **In control** to release the mouse and keyboard.

## Before you start

- Requires Windows x64 with Remote Desktop hosting and child sessions. Windows 11 Pro or Enterprise is recommended. Multiple clients can share one child session.
- Both desktops share your Windows account and file permissions. Only connect clients you trust. [Privacy and data handling](docs/PRIVACY.md#english)
- Closing the viewer leaves the desktop running in the system tray. **Stopping the desktop closes its apps.** Automatic updates wait until the desktop has stopped and the client is idle.

## Star history

[![AstraDesk Star history](https://api.star-history.com/svg?repos=Moresyl/AstraDesk&type=Date)](https://www.star-history.com/#Moresyl/AstraDesk&Date)
