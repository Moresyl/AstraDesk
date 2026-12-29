# Requires PowerShell 7. Only messages the private hidden test window.
[CmdletBinding()]
param([string]$Exe = "$PSScriptRoot\..\build\bin\AstraDesk.exe")

. "$PSScriptRoot\qa-common.ps1"
. "$PSScriptRoot\seat-sample.ps1"

# Synthetic probe pairs must fail closed on ambiguous seat or lock evidence.
$sample = @{
    daemonPid=10; hostPid=20; sessionId=30; channel='test'; lockStateKnown=$true
    hostLocked=$true; lockStateAgeMs=20000; sleepInhibited=$true; control=$false
    state='ready'; connected=$true; disconnectCount=0; disconnectedMs=0; desktopAvailable=$true
    seatReady=$true; seatDesktop='interactive'; inputDesktopActive=$true; seatLocked=$false; heartbeatAgeMs=800
    captureProbe=@{ok=$true;method='dxgi';hostPid=20;sessionId=30}
    user='not recorded'; stateDir='not recorded'
}
$reading = Measure-AstraSeatProbe $sample $sample $sample 60
Assert-Astra ($reading.reason -eq 'ok' -and $reading.hostLocked -and $reading.probeMethod -eq 'dxgi' -and
    !($reading | ConvertTo-Json).Contains('not recorded')) 'Wrong healthy seat sample or private fields'
foreach ($case in @(
    @('connected',$false,'viewer_interrupted'), @('disconnectCount',1,'viewer_interrupted'),
    @('disconnectCount',$null,'viewer_interrupted'), @('disconnectCount','0','viewer_interrupted'),
    @('disconnectedMs','0','viewer_interrupted'), @('disconnectedMs',$null,'viewer_interrupted'),
    @('disconnectedMs',25,'viewer_interrupted'), @('state','detached','viewer_interrupted'),
    @('desktopAvailable',$false,'seat_unavailable'), @('hostPid',21,'identity_changed'), @('sessionId',31,'identity_changed'), @('daemonPid',11,'identity_changed'),
    @('hostLocked',$false,'lock_transition'), @('lockStateAgeMs',2,'lock_transition'), @('lockStateKnown',$false,'host_lock_unknown'),
    @('seatLocked',$null,'seat_unavailable'), @('seatDesktop','locked','seat_unavailable'),
    @('inputDesktopActive','false','seat_unavailable'), @('lockStateKnown','true','host_lock_unknown'),
    @('lockStateAgeMs','10','host_lock_unknown'), @('heartbeatAgeMs',$null,'stale_heartbeat'),
    @('heartbeatAgeMs',12001,'stale_heartbeat'), @('control',$true,'local_control'), @('sleepInhibited',$false,'no_power_request')
)) {
    $changed = $sample.Clone()
    $changed[$case[0]] = $case[1]
    Assert-Astra ((Measure-AstraSeatProbe $sample $sample $changed 65).reason -eq $case[2]) "Failed to detect $($case[0]) change"
}

# Replay time-ordered observations with no real seat or host lock. A complete
# interaction sequence requires a later heartbeat in the *same* lock period.
function Test-AstraCycle([string[]]$Steps, [switch]$Passive) {
    $cycle = New-AstraLockCycle -RequireInteraction:(!$Passive)
    $ms = 0
    foreach ($step in $Steps) {
        $ms += 5000
        $row = @{hostLocked=$true; lockStateAgeMs=60000; heartbeatAgeMs=1000; reason='ok'}
        switch ($step) {
            'unlocked' { $row.hostLocked = $false }
            'unlocked-edit' { $row.hostLocked = $false }
            'unlocking' { $row.hostLocked = $false; $row.reason = 'lock_transition' }
            'locking' { $row.reason = 'lock_transition' }
            'relocked' { $row.lockStateAgeMs = 2000 }
            'old-heartbeat' { $row.heartbeatAgeMs = 6000 }
            'locked' {}
            'locked-edit' {}
            default { throw "Unknown sample $step" }
        }
        Update-AstraLockCycle $cycle $row $ms ($ms+80) -Interaction:($step.EndsWith('-edit'))
    }
    return $cycle.verified
}
Assert-Astra (Test-AstraCycle unlocked,locked,locked,unlocked -Passive) 'Passive cycle rejected'
Assert-Astra (Test-AstraCycle unlocked,locking,locked-edit,locked,unlocking,unlocked-edit) 'Interactive cycle rejected'
Assert-Astra (Test-AstraCycle unlocked,locked-edit,relocked,locked-edit,unlocked-edit) 'Second complete cycle rejected'
foreach ($steps in @(
    'unlocked,unlocked', 'locked-edit,locked,unlocked-edit', 'unlocked,locked-edit,unlocked-edit',
    'unlocked,locked,locked,unlocked-edit', 'unlocked,locked-edit,locked,unlocked',
    'unlocked,locked-edit,old-heartbeat,unlocked-edit', 'unlocked,locked-edit,relocked,locked,unlocked-edit',
    'unlocked,locked-edit,locking,locked,unlocked-edit', 'unlocked,locked-edit,locked'
)) {
    Assert-Astra (!(Test-AstraCycle ($steps.Split(',')))) "False lock proof for $steps"
}
Assert-Astra (!(Test-AstraCycle unlocked,locked,relocked,unlocked -Passive)) 'Passive watch merged different locks'
foreach ($bad in @(@{ok=$false},@{ok=$true;method='gdi';sessionId=30;hostPid=99},($sample.captureProbe + @{points=@()}))) {
    $changed = $sample.Clone()
    $changed.captureProbe = $bad
    Assert-Astra ((Measure-AstraSeatProbe $sample $changed $sample 65).reason -eq 'probe_failed') 'Invalid readback accepted'
}

. "$PSScriptRoot\test-window.ps1"

$instance = Start-AstraTestInstance $Exe
try {
    $proc = $instance.Process
    foreach ($options in @(@('--undo'), @('--fps', '--gpu'))) {
        $plan = & $instance.Exe --channel $instance.Channel --state-dir $instance.StateDir setup-plan @options | ConvertFrom-Json
        Assert-Astra ($plan.dryRun -and !$plan.willLogoff -and !$plan.willRestartService -and
            ($plan.childSessionState -eq 'empty' -or !$plan.canApply) -and
            $plan.undo -eq ($options[0] -eq '--undo')) 'Setup preview did not preserve active sessions'
    }
    $state = Get-AstraResult $instance @{op='status'}
    # Split one UTF-8 character across writes. Follow it with two complete
    # lines in the same write, including an invalid frame and mixed IDs.
    $stream = [IO.Pipes.NamedPipeClientStream]::new('.', "astradesk-control-$($instance.Channel)",
        [IO.Pipes.PipeDirection]::InOut, [IO.Pipes.PipeOptions]::Asynchronous)
    try {
        $stream.Connect(2000)
        $utf8 = [Text.UTF8Encoding]::new($false,$true)
        $crlf = [string][char]13 + [char]10
        $prefix = '  ' + $crlf + '{"id":"first","op":"ping","padding":"' + ('q' * 262144)
        $suffix = '中文"}' + $crlf + '{invalid}' + $crlf + '{"id":42,"op":"status"}' + [char]10
        $bytes = $utf8.GetBytes($prefix + $suffix)
        $stream.Write($bytes, 0, $prefix.Length + 1)
        $stream.Write($bytes, $prefix.Length + 1, $bytes.Length - $prefix.Length - 1)
        $reader = [IO.StreamReader]::new($stream, $utf8)
        $responses = foreach ($i in 0..2) {
            $line = $reader.ReadLineAsync()
            Assert-Astra ($line.Wait(5000) -and $line.Result) "Missing frame $i"
            $line.Result | ConvertFrom-Json -Depth 32
        }
        Assert-Astra ($responses[0].ok -and $responses[0].id -eq 'first' -and
            !$responses[1].ok -and $responses[2].id -eq 42 -and $responses[2].result.daemonPid -eq $proc.Id) 'Stream framing'
    } finally { $stream.Dispose() }
    Assert-Astra (!$state.sleepInhibited) 'Idle daemon inhibited sleep'
    Assert-Astra ($state.desktopAvailable -is [bool] -and !$state.desktopAvailable -and !$state.connected -and
        $state.disconnectCount -eq 0 -and $state.disconnectedMs -eq 0) 'Unexpected idle connection evidence'
    $diagnostic = Get-AstraResult $instance @{op='doctor'}
    Assert-Astra (!($diagnostic.checks | Where-Object { $_.id -in 'codex','cua','claude' })) 'Optional clients in environment checks'
    Assert-Astra ($diagnostic.childSessionState -in 'empty','unknown','ours','other' -and
        (($diagnostic.childSessionState -in 'other','ours') -eq ($diagnostic.childSessionId -gt 0))) 'Inconsistent child slot report'
    Assert-Astra ($state.seatDesktop -eq 'offline' -and !$state.viewer.visible -and
        $null -eq $state.inputDesktopActive -and $null -eq $state.seatLocked) 'Idle daemon invented a child desktop'
    $file = "$($instance.StateDir)\check steps.json"
    '[{"type":"text","text":"中文🌟"},{"type":"key","chord":"ctrl+a"}]' | Set-Content -LiteralPath $file -Encoding utf8BOM
    $dry = & $instance.Exe --channel $instance.Channel --state-dir $instance.StateDir sequence $file --pid 7 --hwnd=4 --json --check | ConvertFrom-Json
    Assert-Astra ($dry.ok -and $dry.result.validated -eq 2 -and $dry.result.completed -eq 0) 'Batch validation should work offline'
    '[{"type":"text","text":"ok"},{"type":"scroll","dy":"bad"}]' | Set-Content -LiteralPath $file
    $bad = & $instance.Exe --channel $instance.Channel --state-dir $instance.StateDir sequence $file --check --json | ConvertFrom-Json
    Assert-Astra (!$bad.ok -and $bad.failedIndex -eq 1 -and $bad.completed -eq 0) 'Validation missed a malformed tail'
    $cliFlags = @('--channel',$instance.Channel,'--state-dir',$instance.StateDir,'--json')
    foreach ($cmd in @(
        ,@('window','move','--pid','1','--hwnd','1','--x','-30','--y','0','--width','600','--height','320')
        ,@('windows','--query','--lang','--pid','1')
        ,@('act','set_value','--value','--channel','--pid','1','--hwnd','1','--id','field')
        ,@('act','scroll','--amount','small','--direction','left','--pid','1','--hwnd','1','--name','list')
    )) {
        $reply = & $instance.Exe @cliFlags @cmd | ConvertFrom-Json
        Assert-Astra ($reply.errorCode -eq 'seat_not_ready') "CLI parsing failed on $($cmd[0])"
    }
    $apps = Get-AstraResult $instance @{op='apps.status'}
    Assert-Astra ($apps.sessionId -eq 0 -and !$apps.codex.running -and !$apps.cua.running) 'Host apps reported as seat apps'
    $snapshot = Get-AstraResult $instance @{op='status'}
    Assert-Astra ($snapshot.appsSampled -and $snapshot.codex.present -eq $apps.codex.present -and
                  $snapshot.cua.present -eq $apps.cua.present -and !$snapshot.cua.running) 'Status lost optional client flags'
    foreach ($op in @('seat.bootstrap','seat.attach')) {
        $reply = Invoke-AstraRpc $instance @{op=$op;sessionId=$proc.SessionId;stateDir=$instance.StateDir}
        Assert-Astra ($reply.errorCode -eq 'wrong_peer') 'Non-seat client passed host verification'
    }
    $d = Get-AstraResult $instance @{op='display.set';width=1600;height=900;scale=125}
    Assert-Astra ($d.persisted -and !$d.applied -and $d.startup.width -eq 1600) 'Offline display persistence'
    $tmp = Invoke-AstraRpc $instance @{op='display.set';width=1280;persist=$false}
    Assert-Astra ($tmp.errorCode -eq 'seat_not_ready') 'Temporary size was saved offline'
    foreach ($invalid in @(639,8193,4294968896,'1600')) {
        $bad = Invoke-AstraRpc $instance @{op='display.set';width=$invalid}
        Assert-Astra ($bad.errorCode -eq 'bad_display') 'Invalid size accepted'
    }
    $null = Get-AstraResult $instance @{op='seat.language';language='en'}
    $display = Get-AstraResult $instance @{op='display.get'}
    $config = Get-Content -LiteralPath "$($instance.StateDir)\config.json" -Raw | ConvertFrom-Json
    Assert-Astra ($display.width -eq 1600 -and $display.scale -eq 125 -and $config.language -eq 'en' -and $config.width -eq 1600) 'Language/display save lost settings'
    [AstraTestWindow]::Notify($proc.Id, $proc.SessionId + 1, 7)
    $other = Get-AstraResult $instance @{op='status'}
    Assert-Astra ($state.hostLocked -eq $other.hostLocked) 'Reacted to a different session'
    [AstraTestWindow]::Notify($proc.Id, $proc.SessionId, 7)
    $locked = Get-AstraResult $instance @{op='status'}
    Assert-Astra ($locked.lockStateKnown -and $locked.hostLocked -and !$locked.control) 'Lock transition'
    $take = Invoke-AstraRpc $instance @{op='seat.control'; control=$true}
    Assert-Astra ($take.errorCode -eq 'host_locked') 'Local control was allowed during lock'
    $sign = Invoke-AstraRpc $instance @{op='seat.signin'}
    Assert-Astra ($sign.errorCode -eq 'host_locked') 'Sign-in was allowed during lock'
    [AstraTestWindow]::Notify($proc.Id, $proc.SessionId, 8)
    $after = Get-AstraResult $instance @{op='status'}
    Assert-Astra (!$after.hostLocked -and !$after.control -and !$after.sleepInhibited) 'Unlock transition'
    if ($state.hostLocked) { [AstraTestWindow]::Notify($proc.Id, $proc.SessionId, 7) }
    # This instance has no seat and never requests one. Exercise the real CLI
    # path including both agent identity and environment-only token forwarding.
    $grant = Get-AstraResult $instance @{op='lease';action='acquire';agent='smoke';startSeat=$false}
    Assert-Astra ($grant.granted -and $grant.token) 'Could not acquire the CLI test lease'
    $prior = $env:ASTRADESK_TOKEN
    try {
        $env:ASTRADESK_TOKEN = $null
        $deny = & $instance.Exe --channel $instance.Channel --state-dir $instance.StateDir --agent smoke stop --json | ConvertFrom-Json
        Assert-Astra (!$deny.ok -and $deny.errorCode -eq 'lease_required') 'Unowned stop accepted'
        $env:ASTRADESK_TOKEN = $grant.token
        $foreign = Join-Path $instance.StateDir '另一个配置'
        $mismatch = & $instance.Exe --channel $instance.Channel --state-dir $foreign --agent smoke language zh --json | ConvertFrom-Json
        Assert-Astra (!$mismatch.ok -and $mismatch.errorCode -eq 'wrong_peer') 'CLI accepted a different state directory'
        $config = Get-Content -LiteralPath "$($instance.StateDir)\config.json" -Raw | ConvertFrom-Json
        Assert-Astra ($config.language -eq 'en') 'CLI modified the wrong profile'
        $allow = & $instance.Exe --channel $instance.Channel --state-dir $instance.StateDir --agent smoke stop --json | ConvertFrom-Json
        Assert-Astra ($allow.ok -and $allow.result.state -eq 'stopped') 'Lease owner stop rejected'
    } finally {
        $env:ASTRADESK_TOKEN = $prior
        $null = Get-AstraResult $instance @{op='lease';action='release';agent='smoke';token=$grant.token}
    }
    $pixels = & $instance.Exe --channel $instance.Channel --state-dir $instance.StateDir pixels 9 12 --rgb ffc012 20 25 --wait 800 --tolerance 5 --check --json | ConvertFrom-Json
    Assert-Astra ($pixels.ok -and $pixels.result.points.Count -eq 2 -and $pixels.result.waitMs -eq 800 -and
        $pixels.result.points[0].rgb -eq 'ffc012' -and $pixels.result.points[1].y -eq 25) 'Pixel query arguments'
    $probe = & $instance.Exe --channel $instance.Channel --state-dir $instance.StateDir status --probe --json | ConvertFrom-Json
    Assert-Astra ($probe.captureProbe.errorCode -eq 'seat_not_ready' -and !$probe.captureProbe.ok -and
                  !$probe.captureProbe.data -and !$probe.seatReady) 'A status probe must never capture the parent'
    $cli = & $instance.Exe --channel $instance.Channel --state-dir $instance.StateDir status --json | ConvertFrom-Json
    Assert-Astra ($cli.daemonPid -eq $proc.Id -and $cli.state -eq 'stopped') 'CLI status identity'
    $refused = $false
    try {
        & "$PSScriptRoot\watch-seat.ps1" -Exe $instance.Exe -Channel $instance.Channel -StateDir $instance.StateDir -WatchSeconds 1
    } catch { $refused = $_.Exception.Message.StartsWith('No running child seat') }
    Assert-Astra $refused 'Watch must reject an empty child seat'
    "PASS isolated daemon, CLI, synthetic lock and unlock, foreign-session rejection. Logs in $($instance.StateDir)"
} finally {
    Stop-AstraTestInstance $instance
}
'PASS clean exit'
