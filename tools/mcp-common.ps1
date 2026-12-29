# MCP stdio helpers for isolated development tests.
function Open-TestClient($Instance, [switch]$ReadOnly, [switch]$AutoDaemon, [string[]]$Command = @('mcp')) {
    $cfg = [Diagnostics.ProcessStartInfo]::new($Instance.Exe)
    $cfg.CreateNoWindow = $true
    $cfg.UseShellExecute = $false
    $cfg.RedirectStandardInput = $cfg.RedirectStandardOutput = $cfg.RedirectStandardError = $true
    $cfg.StandardInputEncoding = $cfg.StandardOutputEncoding = [Text.UTF8Encoding]::new($false)
    $null = $cfg.Environment.Remove('ASTRADESK_TOKEN')
    foreach ($a in ($Command + @('--channel',$Instance.Channel,'--state-dir',$Instance.StateDir))) { $cfg.ArgumentList.Add($a) }
    if ($ReadOnly) { $cfg.ArgumentList.Add('--read-only') }
    if ($AutoDaemon) { $cfg.ArgumentList.Add('--auto-daemon') }
    $client = [Diagnostics.Process]::Start($cfg)
    $client.StandardInput.AutoFlush = $true
    return $client
}

function Send-TestMessage($Client, $Message) {
    $Client.StandardInput.WriteLine(($Message | ConvertTo-Json -Depth 20 -Compress))
}

function Invoke-TestMethod($Client, [string]$Method, [hashtable]$Params = @{}) {
    $id = [guid]::NewGuid().ToString('N')
    Send-TestMessage $Client @{jsonrpc='2.0';id=$id;method=$Method;params=$Params}
    $read = $Client.StandardOutput.ReadLineAsync()
    Assert-Astra ($read.Wait(12000) -and $read.Result) "No response to $Method"
    $msg = $read.Result | ConvertFrom-Json -Depth 48
    Assert-Astra ($msg.id -eq $id -and $msg.jsonrpc -eq '2.0' -and !$msg.error) "Bad response to $Method"
    return $msg.result
}

function Invoke-TestTool($Client, [string]$Tool, [hashtable]$Arguments = @{}) {
    return Invoke-TestMethod $Client 'tools/call' @{name="astradesk_$Tool";arguments=$Arguments}
}

function Wait-TestRelease($Instance) {
    $end = [DateTime]::UtcNow.AddSeconds(6)
    do {
        $s = Get-AstraResult $Instance @{op='lease.status'}
        if (!$s.held -and !$s.restoring) { return }
        Start-Sleep -Milliseconds 100
    } while ([DateTime]::UtcNow -lt $end)
    throw 'Client lease did not expire on exit'
}
