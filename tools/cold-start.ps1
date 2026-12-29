#requires -Version 7.2
# Two simultaneous generated MCP profiles, no prior daemon and no child session.
param([string]$Exe = "$PSScriptRoot\..\build\bin\AstraDesk.exe")
. "$PSScriptRoot\qa-common.ps1"
. "$PSScriptRoot\mcp-common.ps1"

$channel = 'qa' + [guid]::NewGuid().ToString('N').Substring(0, 14)
$dir = [IO.Directory]::CreateDirectory("$PSScriptRoot\..\build\qa\冷启动 $channel").FullName
$instance = [pscustomobject]@{
    Exe=(Resolve-Path -LiteralPath $Exe).Path; Channel=$channel; StateDir=$dir; Process=$null
}
$clients = @()
try {
    foreach ($i in 0..1) {
        $c = Open-TestClient $instance -AutoDaemon
        $clients += $c
        $null = Invoke-TestMethod $c initialize @{protocolVersion='2025-11-25'}
        $null = Invoke-TestMethod $c 'tools/list'
        $state = (Invoke-TestTool $c status @{probeCapture=$true}).structuredContent
        Assert-Astra ($state.captureProbe.errorCode -eq 'not_running' -and !$state.captureProbe.ok) 'Offline probe failed'
        Assert-Astra ($state.state -eq 'offline' -and !$state.daemonRunning) 'Discovery started the daemon'
        $catalog = (Invoke-TestTool $c apps).structuredContent
        Assert-Astra (!$catalog.sessionId -and $catalog.agents.Count -ge 12) 'Offline apps failed'
    }
    foreach ($i in 0..1) {
        Send-TestMessage $clients[$i] @{id=$i;jsonrpc='2.0';method='tools/call';params=@{
            name='astradesk_lease';arguments=@{action='acquire';startSeat=$false;agent="client$i"}
        }}
    }
    $replies = foreach ($c in $clients) {
        $line = $c.StandardOutput.ReadLineAsync()
        Assert-Astra ($line.Wait(15000) -and $line.Result) 'Cold start returned no response'
        ($line.Result | ConvertFrom-Json -Depth 32).result.structuredContent
    }
    $s = Get-AstraResult $instance @{op='status'}
    Assert-Astra ($s.channel -eq $channel -and $s.stateDir -eq $dir -and $s.daemonRunning -and $s.daemonPid) 'Unexpected cold daemon'
    $instance.Process = [Diagnostics.Process]::GetProcessById($s.daemonPid)
    $null = $instance.Process.Handle
    Assert-Astra ($instance.Process.Path -eq $instance.Exe -and !$s.sessionId -and !$s.viewer.visible -and
        $s.windowVisible -eq $false -and $s.state -eq 'stopped') 'Cold start displayed a viewer or created a seat'
    Assert-Astra (@($replies | Where-Object granted).Count -eq 1 -and
        @($replies | Where-Object holder).Count -eq 1) 'Racing MCP writers did not obtain exactly one lease'
    foreach ($c in $clients) {
        $checked = (Invoke-TestTool $c status).structuredContent
        Assert-Astra ($checked.daemonPid -eq $instance.Process.Id) 'Clients did not converge on the same daemon'
    }
    $other = [pscustomobject]@{Exe=$instance.Exe;Channel=$channel;StateDir="$dir\other"}
    $foreign = Open-TestClient $other -AutoDaemon
    $clients += $foreign
    $null = Invoke-TestMethod $foreign initialize @{protocolVersion='2025-11-25'}
    $bad = Invoke-TestTool $foreign status
    Assert-Astra ($bad.isError -and $bad.structuredContent.errorCode -eq 'wrong_peer') 'Wrong state directory accepted'
    'PASS passive discovery, racing cold startup, single hidden daemon, lease exclusivity and wrong-profile rejection'
} finally {
    foreach ($c in $clients) {
        if (!$c.HasExited) { $c.StandardInput.Close(); if (!$c.WaitForExit(3000)) { $c.Kill() } }
        $c.Dispose()
    }
    if (!$instance.Process) {
        try {
            $last = Get-AstraResult $instance @{op='status'} 1000
            if ($last.stateDir -eq $dir -and $last.channel -eq $channel) {
                $instance.Process = [Diagnostics.Process]::GetProcessById($last.daemonPid)
                $null = $instance.Process.Handle
            }
        } catch {}
    }
    if ($instance.Process) { Stop-AstraTestInstance $instance }
}
