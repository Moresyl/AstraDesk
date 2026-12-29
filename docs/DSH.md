# Check AstraDesk from DeepSeek Harness

This unofficial integration adds one local stdio server to a Windows DSH host that already runs the [MCP manager](https://github.com/deepseek-ai/deepseek-harness/blob/master/packages/mcp/mcp-manager/README.md#declaring-a-server-as-its-own-row). The examples expose only `astradesk_status`. Checking the connection does not start a desktop, capture the screen or send input.

Run **one** of the following examples in PowerShell 7 from the folder containing `AstraDesk.exe`. Each prints a patch for review. Keep it local because it contains absolute paths.

## AstraDesk 0.5.2 and later

```powershell
.\AstraDesk.exe mcp-config dsh --only astradesk_status --read-only | Out-Host
```

The output uses JSON syntax, which is valid YAML. The **Read only** option in the [MCP panel](images/mcp-read-en.png) offers 15 tools, including screenshots. Use the command above to limit DSH to one tool.

## AstraDesk 0.5.1

Wrap the generic server in the same DSH row without upgrading.

```powershell
$config = .\AstraDesk.exe --agent dsh mcp-config generic --only astradesk_status --read-only | ConvertFrom-Json
$spec = $config.mcpServers.astradesk
if (!$spec.command -or !$spec.args -or (@($spec.command) + $spec.args -match '\$\{')) {
    throw 'Check the executable path and arguments for missing values or DSH placeholders.'
}
$row = @{
    id = 'mcp-server-astradesk'
    name = '@deepseek-ai/dsh-mcp-manager/server'
    config = @{
        serverName = 'astradesk'
        transport = 'stdio'
        command = $spec.command
        args = $spec.args
    }
}
ConvertTo-Json -Depth 8 -InputObject @(@{ insert = @($row) })
```

## Load and check

1. Save the complete output to a **new** UTF-8 file, for example `astradesk.patch.yml`. Check the executable path. If the host already defines `astradesk` or `mcp-server-astradesk`, update the existing entry instead of adding a duplicate.
2. Add `--patch "C:\path\to\astradesk.patch.yml"` to your DSH host's usual launch command at its next start. The overlay inserts a single row and preserves the existing server list.
3. Check that the server exposes exactly one tool. Call `mcp__astradesk__astradesk_status` with `{}`. A reply with `daemonRunning=false` means MCP works but AstraDesk is closed. Open AstraDesk with the same profile and check again. A running viewer can still report `desktopAvailable=false` while the desktop is stopped.
4. To disconnect, remove the overlay from the DSH launch command and reload the host. Wait for the tool to disappear. Leave AstraDesk running to preserve any open desktop.

Tested with the DSH MCP manager, MCP client and tools packages at `0.4.0-rc.2` and the Cordis plugin loader at `1.3.0`. The component test parsed the patch, loaded its row, verified the process ID and channel, removed the row and repeated the check. It used a stopped test desktop and no online model. The full DSH application and its startup flags were outside this test.
