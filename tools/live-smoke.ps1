#requires -Version 7.2
# Native seat acceptance. Never locks, unlocks or changes settings on the Windows host.
# -RunSeat is opt-in. Even then an existing child session always causes a skip.
[CmdletBinding()]
param(
    [string]$Exe = "$PSScriptRoot\..\build\bin\AstraDesk.exe",
    [switch]$RunSeat,
    [switch]$RequireLockCycle,
    [ValidateRange(0,39600)][int]$WatchSeconds = 0,
    [string]$Root = "$PSScriptRoot\..\build\live"
)
. "$PSScriptRoot\qa-common.ps1"
. "$PSScriptRoot\seat-sample.ps1"
if ($RequireLockCycle -and (!$RunSeat -or !$WatchSeconds)) {
    throw '-RequireLockCycle needs both -RunSeat and a positive -WatchSeconds'
}

function Test-SeatIdentity($Instance, $Owner) {
    $status = Get-AstraResult $Instance @{op='status'}
    Assert-Astra ($status.daemonPid -eq $Instance.Process.Id -and $status.channel -eq $Instance.Channel -and
        $status.stateDir -eq $Instance.StateDir -and $status.sessionId -gt 0 -and
        $status.sessionId -ne $Instance.Process.SessionId -and $status.hostPid -gt 0) 'Not our isolated test session'
    if ($Owner) {
        Assert-Astra ($status.sessionId -eq $Owner.sessionId -and $status.hostPid -eq $Owner.hostPid) 'Seat identity changed'
    }
    $worker = Get-Process -Id $status.hostPid -ErrorAction Stop
    Assert-Astra ($worker.SessionId -eq $status.sessionId -and $worker.Path -eq $Instance.Exe) 'Unexpected host executable'
    $identity = Get-AstraResult $Instance @{op='seat.identity'}
    Assert-Astra ($identity.sessionId -eq $status.sessionId -and $identity.pid -eq $status.hostPid -and
        $identity.channel -eq $Instance.Channel -and $identity.stateDir -eq $Instance.StateDir) 'Seat peer mismatch'
    return $status
}

function Wait-SeatInteractive($Instance, $Owner) {
    # The seat pipe starts before Windows has switched away from its sign-in desktop.
    $clock = [Diagnostics.Stopwatch]::StartNew()
    do {
        $status = Test-SeatIdentity $Instance $Owner
        Assert-Astra ($status.connected -and !$status.control -and
            $status.disconnectCount -eq $Owner.disconnectCount) 'Viewer interrupted while waiting for desktop input'
        if ($status.desktopAvailable -and $status.seatDesktop -eq 'interactive' -and
            $status.inputDesktopActive -and !$status.seatLocked) { return }
        Start-Sleep -Milliseconds 200
    } while ($clock.Elapsed.TotalSeconds -lt 30)
    throw "No interactive seat heartbeat (state=$($status.seatDesktop), locked=$($status.seatLocked))"
}

function Start-SeatFixture($Instance, [string]$Name) {
    $fixture = Get-AstraResult $Instance @{op='exec.start'; shell=$false; command=$Instance.Exe
        args=@('--channel', $Instance.Channel, '--state-dir', $Instance.StateDir, 'selftest', "--fixture-$Name")}
    Assert-Astra ($fixture.id -and $fixture.pid -gt 0) "Could not start $Name check"
    return $fixture
}

# Read only our fixture's marker pixels. A black or stale image cannot pass.
function Test-SeatMarker($Instance, [int]$X, [int]$Y, [bool]$Green, [string]$Previous = '') {
    $target = if ($Green) { '#20D654' } else { '#E1362A' }
    $colors = Get-AstraResult $Instance @{op='pixels'; points=@(@{x=$X;y=$Y;rgb=$target},@{x=($X+1);y=$Y})
                                       tolerance=24;waitMs=4000} 10000
    Assert-Astra ($colors.matched -and !$colors.timedOut -and $colors.points.Count -eq 2 -and
        $colors.points[0].matched -and !$colors.data) 'Raw marker pixels did not match'
    $end = [DateTimeOffset]::Now.AddSeconds(6)
    $req = @{op='screenshot'; inline=$true; format='png'; cursor=$false
             region=@{x=($X - 2);y=($Y - 2);width=5;height=5}}
    if ($Previous) { $req.ifFrame = $Previous; $req.waitMs = 2000 }
    do {
        $img = Get-AstraResult $Instance $req 12000
        if ($Previous) {
            Assert-Astra ($img.baselineMatched -and $img.samples -ge 1) 'Marker baseline lost'
            if ($img.unchanged) { continue }
            Assert-Astra (!$img.timedOut -and $img.frameId -ne $Previous) 'Marker frame did not advance'
            $Previous = $img.frameId
            $req.ifFrame = $Previous
        }
        $stream = [IO.MemoryStream]::new([Convert]::FromBase64String($img.data))
        try {
            $bitmap = [Drawing.Bitmap]::new($stream)
            try { $color = $bitmap.GetPixel(2, 2) } finally { $bitmap.Dispose() }
        } finally { $stream.Dispose() }
        if ($Green -and $color.G -gt 160 -and $color.R -lt 100) { return }
        if (!$Green -and $color.R -gt 170 -and $color.G -lt 110) {
            $req.ifFrame = $img.frameId
            $req.waitMs = 150
            $static = Get-AstraResult $Instance $req 12000
            Assert-Astra ($static.baselineMatched -and $static.unchanged -and $static.timedOut -and
                !$static.data -and $static.elapsedMs -ge 150) 'Static marker did not time out cleanly'
            return $img.frameId
        }
        Start-Sleep -Milliseconds 150
    } while ([DateTimeOffset]::Now -lt $end)
    throw 'Seat did not render the expected marker'
}

function Test-SeatEditor($Instance) {
    $editor = Start-SeatFixture $Instance 'seat'
    $win = Get-AstraResult $Instance @{op='desktop.wait'; pid=$editor.pid; title='AstraDesk input check'; timeoutMs=10000} 15000
    Assert-Astra ($win.pid -eq $editor.pid -and $win.className -eq 'AstraDeskSeatFixture') 'Unexpected test window'
    $exact = @{pid=$editor.pid;hwnd=$win.hwnd}
    $filtered = Get-AstraResult $Instance @{op='desktop.windows';pid=$editor.pid;title='AstraDesk input check'}
    Assert-Astra ($filtered.count -eq 1 -and $filtered.windows[0].hwnd -eq $win.hwnd) 'Window filter mismatch'
    $focus = Get-AstraResult $Instance ($exact + @{op='desktop.focus'})
    Assert-Astra ($focus.pid -eq $editor.pid -and $focus.hwnd -eq $win.hwnd) 'Refusing to type into a different window'
    $observe = Get-AstraResult $Instance @{op='desktop.observe'; windows=$false}
    Assert-Astra ($observe.foreground.hwnd -eq $win.hwnd -and $observe.focused) 'Test editor has no UIA focus'
    $tree = Get-AstraResult $Instance ($exact + @{op='desktop.elements';includeActions=$true})
    Assert-Astra ($tree.pid -eq $editor.pid -and ($tree.elements | Where-Object { $_.kind -eq 'edit' -and $_.focused -and $_.rect.width -gt 0 })) 'Test editor absent from control tree'
    $view = Get-AstraResult $Instance ($exact + @{op='desktop.inspect';maxWidth=320;includeActions=$true})
    Assert-Astra ($view.hwnd -eq $win.hwnd -and $view.count -gt 1 -and $view.image.width -le 320 -and
        $view.image.region.width -gt 0 -and $view.image.data.StartsWith('/9j/') -and $view.image.frameId) 'Combined inspection'
    $selector = @{pid=$editor.pid;hwnd=$win.hwnd;automationId='8';kind='edit'}
    $match = Get-AstraResult $Instance ($selector + @{op='desktop.wait_element';enabled=$true;timeoutMs=1000})
    Assert-Astra ($match.matches -eq 1 -and $match.element.focused) 'Wrong editor control'
    foreach ($value in '中文表单','') {
        $write = Get-AstraResult $Instance ($selector + @{op='desktop.act';action='set_value';value=$value})
        Assert-Astra ($write.verified -and $write.dispatched) 'Editor write was not confirmed'
    }
    $last = $exact + @{name='AstraDesk Row 24';kind='treeitem'}
    $scroll = Get-AstraResult $Instance ($last + @{op='desktop.act';action='scroll_into_view'})
    Assert-Astra $scroll.dispatched 'Scroll to last tree item failed'
    $until = [DateTimeOffset]::Now.AddSeconds(4)
    do {
        $row = Get-AstraResult $Instance ($last + @{op='desktop.wait_element';timeoutMs=500})
        if ($row.element.offscreen -eq $false) { break }
        Start-Sleep -Milliseconds 100
    } while ([DateTimeOffset]::Now -lt $until)
    Assert-Astra ($row.element.offscreen -eq $false) 'Tree item remained offscreen'
    $action = Get-AstraResult $Instance ($selector + @{op='desktop.act';action='focus'})
    Assert-Astra ($action.dispatched -and $action.action -eq 'focus') 'Could not focus the verified editor'
    $ready = Get-AstraResult $Instance @{op='exec.read'; id=$editor.id; waitMs=5000}
    Assert-Astra ($ready.output.Trim() -match '^READY (\d+) (\d+)$') 'No marker coordinates from test editor'
    $x = [int]$Matches[1]
    $y = [int]$Matches[2]
    $markerId = Test-SeatMarker $Instance $x $y $false
    $again = Get-AstraResult $Instance @{op='desktop.observe'; windows=$false}
    Assert-Astra ($again.foreground.hwnd -eq $win.hwnd) 'Test editor lost focus'
    $batch = Get-AstraResult $Instance @{op='input.sequence';expectedHwnd=$win.hwnd;expectedPid=$editor.pid
        actions=@(@{type='text';text='中文'}, @{type='pause';ms=25}, @{type='text';text='-OK'})}
    Assert-Astra ($batch.completed -eq 3) 'Input sequence interrupted'
    $ack = Get-AstraResult $Instance @{op='exec.read'; id=$editor.id; waitMs=5000}
    Assert-Astra ($ack.output -eq 'INPUT_OK') 'Unicode input marker was not acknowledged'
    Test-SeatMarker $Instance $x $y $true $markerId
    $move = Get-AstraResult $Instance ($exact + @{op='desktop.window';action='move';x=8;y=8;width=500;height=240})
    Assert-Astra ($move.verified -and $move.window.rect.width -eq 500 -and $move.window.rect.y -eq 8) 'Editor move failed'
    foreach ($verb in 'maximize','restore','minimize','restore','focus') {
        $change = Get-AstraResult $Instance ($exact + @{op='desktop.window';action=$verb})
        Assert-Astra ($change.verified -and $change.window.pid -eq $editor.pid) "Window state change failed for $verb"
    }
    $end = Get-AstraResult $Instance ($exact + @{op='desktop.window';action='close'})
    Assert-Astra ($end.closed -and $end.verified) 'Editor did not close normally'
}

function Test-SeatFrame($Instance) {
    $health = Get-AstraResult $Instance @{op='status';probeCapture=$true} 9000
    $probe = $health.captureProbe
    Assert-Astra ($probe.ok -and $probe.hostPid -eq $health.hostPid -and $probe.sessionId -eq $health.sessionId -and
        !$probe.points -and !$probe.data -and $probe.method -in 'gdi','dxgi') 'Seat capture probe failed'
    $frame = Get-AstraResult $Instance @{op='screenshot'; inline=$true; format='png'; maxWidth=640; cursor=$false} 15000
    Assert-Astra (!$frame.path -and $frame.data.StartsWith('iVBOR') -and $frame.width -gt 0 -and $frame.width -le 640 -and
        $frame.height -gt 0 -and $frame.bytes -gt 128) 'Seat did not return an in-memory PNG'
    $roi = @{x=4;y=4;width=144;height=96}
    $req = @{op='screenshot';inline=$true;format='jpeg';cursor=$false;region=$roi;maxWidth=72}
    $crop = Get-AstraResult $Instance $req 15000
    Assert-Astra ($crop.frameId -and $crop.region.x -eq 4 -and $crop.width -eq 72 -and $crop.height -eq 48 -and $crop.data.StartsWith('/9j/')) 'JPEG crop'
    $req.ifFrame = $crop.frameId
    $next = Get-AstraResult $Instance $req 15000
    if ($next.unchanged) {
        Assert-Astra (!$next.data -and $next.bytes -eq 0 -and $next.frameId -eq $crop.frameId) 'Unchanged frame carried image data'
    } else {
        Assert-Astra ($next.frameId -ne $crop.frameId -and $next.data.StartsWith('/9j/')) 'Changed frame lost its image'
    }
    return $frame.method
}

$instance = Start-AstraTestInstance $Exe $Root
$owner = $null
$attempt = $false
$record = [ordered]@{started=[DateTimeOffset]::Now.ToString('o'); outcome='failed'; channel=$instance.Channel;
    requireLockCycle=$RequireLockCycle.IsPresent; lockCycle=$false; transitions=0; lockedSamples=0;
    lockedInteraction=$false; unlockedSamples=0; heartbeatAdvances=0; verifiedUnlock=$false; stopped=$false}
try {
    $record.sha256 = (Get-FileHash -LiteralPath $instance.Exe).Hash
    $doctor = Get-AstraResult $instance @{op='doctor'}
    $existing = @($doctor.checks | Where-Object id -eq 'existing')
    if ($existing.Count -ne 1 -or $existing[0].state -ne 'pass') {
        $record.outcome = 'skipped_existing'
        if ($RequireLockCycle) { throw 'SKIP child session occupied or unknown. Lock cycle not tested. No seat operation requested.' }
        'SKIP Windows child session is occupied or could not be verified. No seat operation was requested.'
        return
    }
    if (!$doctor.ok) {
        $record.outcome = 'skipped_prerequisites'
        if ($RequireLockCycle) { throw 'SKIP doctor found unmet prerequisites. Lock cycle not tested. No system settings changed.' }
        "SKIP doctor found $($doctor.failures) failed checks. No system settings were changed."
        return
    }
    if (!$RunSeat) {
        $record.outcome = 'preflight_only'
        'PASS preflight. Use -RunSeat to exercise a disposable child session.'
        return
    }

    $attempt = $true
    $ready = Get-AstraResult $instance @{op='seat.start'; prompt=$false; reuseExisting=$true; timeoutMs=150000} 160000
    $owner = Test-SeatIdentity $instance $ready
    Assert-Astra ($owner.state -eq 'ready' -and !$owner.control) 'Expected a ready, unattended seat'
    Assert-Astra ($ready.connected -and $owner.connected -and $ready.disconnectCount -eq 0 -and
        $owner.disconnectCount -eq 0) 'Viewer interrupted during startup'
    $record.sessionId = $owner.sessionId
    $record.hostPid = $owner.hostPid
    $watch = Start-SeatFixture $instance 'watch'
    $tick = Get-AstraResult $instance @{op='exec.read'; id=$watch.id; waitMs=5000}
    Assert-Astra ($tick.running -and $tick.output.Trim().StartsWith('0')) 'Heartbeat job did not start'
    Wait-SeatInteractive $instance $owner
    Test-SeatEditor $instance
    $record.input = $true
    $record.capture = Test-SeatFrame $instance
    $before = Get-AstraResult $instance @{op='display.get'}
    $target = if ($before.width -eq 1280) { @(1600,900) } else { @(1280,720) }
    $temp = Get-AstraResult $instance @{op='display.set'; width=$target[0]; height=$target[1]; persist=$false} 110000
    Assert-Astra ($temp.applied -and !$temp.persisted -and $temp.width -eq $target[0] -and $temp.height -eq $target[1]) 'Live display did not change'
    $reset = Get-AstraResult $instance @{op='display.set'; reset=$true} 110000
    Assert-Astra ($reset.width -eq $owner.startupDisplay.width -and $reset.height -eq $owner.startupDisplay.height) 'Display reset failed'
    $record.displayMethod = $temp.method
    $prev = Test-SeatIdentity $instance $owner
    Assert-Astra ($prev.state -eq 'ready' -and $prev.connected -and $prev.disconnectCount -eq $owner.disconnectCount) 'Display change interrupted the viewer'
    foreach ($operation in 'seat.reconnect','seat.signin') {
        $result = Get-AstraResult $instance @{op=$operation}
        Assert-Astra ($result.state -eq 'ready' -and $result.connected -and
            $result.disconnectCount -eq $owner.disconnectCount -and $result.reconnectCount -eq $prev.reconnectCount -and
            $result.hostPid -eq $owner.hostPid -and $result.sessionId -eq $owner.sessionId) "$operation interrupted a connected desktop"
    }
    $record.preservedConnection = $true
    Wait-SeatInteractive $instance $owner
    $cycle = New-AstraLockCycle -RequireInteraction
    $clock = [Diagnostics.Stopwatch]::StartNew()
    $previous = 0
    do {
        $startMs = $clock.ElapsedMilliseconds
        $status = Get-AstraResult $instance @{op='status'; probeCapture=$true} 9000
        Assert-Astra ($status.hostPid -eq $owner.hostPid -and $status.sessionId -eq $owner.sessionId -and
            $status.daemonPid -eq $owner.daemonPid -and $status.channel -ceq $owner.channel -and
            $status.stateDir -eq $owner.stateDir -and !$status.control) 'Unexpected session or local control'
        $tick = Get-AstraResult $instance @{op='exec.read'; id=$watch.id; waitMs=3500}
        Assert-Astra ($tick.running -and !$tick.truncated -and !$tick.hasMore -and $tick.id -eq $watch.id -and
            $tick.output -match '^(?:\d+\r?\n)+\z') 'Unexpected background job output'
        $sequence = [int](($tick.output.Trim() -split '\s+')[-1])
        Assert-Astra ($sequence -gt $previous) 'Background job did not advance'
        $previous = $sequence
        $record.heartbeatAdvances++
        $interact = !$cycle.verified -and $cycle.seenUnlocked -and (
            ($status.hostLocked -and !$cycle.interacted) -or
            (!$status.hostLocked -and $cycle.fresh -and $cycle.interacted))
        if ($interact) {
            $method = Test-SeatFrame $instance
            Test-SeatEditor $instance
        }
        $after = Test-SeatIdentity $instance $owner
        $endMs = $clock.ElapsedMilliseconds
        $row = Measure-AstraSeatProbe $owner $status $after ($endMs - $startMs)
        $row | Add-Member -NotePropertyMembers @{jobSequence=$sequence; editorChecked=$interact}
        $row | Export-Csv -LiteralPath "$($instance.StateDir)\live-samples.csv" -Append -Encoding utf8
        Assert-Astra ($row.reason -in 'ok','lock_transition' -and !$after.control) "Unhealthy seat sample ($($row.reason))"
        $firstUnlocked = !$cycle.seenUnlocked
        Update-AstraLockCycle $cycle $row $startMs $endMs -Interaction:$interact
        $record.lockCycle = $cycle.verified
        if ($row.reason -eq 'lock_transition') {
            $record.transitions++
        } elseif ($row.hostLocked) {
            $record.lockedSamples++
            if ($interact) { $record.lockedInteraction = $true; $record.lockedCapture = $method }
            if ($cycle.fresh -and $cycle.interacted -and !$record.lockedHeartbeat) {
                $record.lockedHeartbeat = $true
                'PASS interaction and fresh heartbeat while locked. Waiting for a normal unlock.'
            }
        } else {
            $record.unlockedSamples++
            if ($record.lockedSamples) { $record.verifiedUnlock = $true }
            if ($firstUnlocked -and $WatchSeconds) {
                'READY for a manual host lock. Leave time for the marker and two probes before unlocking.'
            }
            if ($interact) { $record.unlockedCapture = $method }
        }
        $record | ConvertTo-Json | Set-Content -LiteralPath "$($instance.StateDir)\live.json"
        $left = 1000 * $WatchSeconds - $clock.ElapsedMilliseconds
        if ($left -le 0) { break }
        Start-Sleep -Milliseconds ([int][Math]::Min(5000.0,$left))
    } while ($true)
    $null = Get-AstraResult $instance @{op='exec.cancel'; id=$watch.id}
    if ($RequireLockCycle -and !$record.lockCycle) {
        $record.outcome = 'lock_incomplete'
        throw 'No complete unlocked, interactive locked, fresh heartbeat, interactive unlocked cycle'
    }
    $end = Test-SeatIdentity $instance $owner
    $record.disconnects = $end.disconnectCount - $owner.disconnectCount
    Assert-Astra ($end.desktopAvailable -and $end.connected -and $record.disconnects -eq 0) 'Viewer interrupted during test'
    $record.outcome = 'passed'
} finally {
    try {
        if ($attempt) {
            $current = Get-AstraResult $instance @{op='status'}
            if ($current.hostPid) { $null = Test-SeatIdentity $instance $owner }
            $stop = Get-AstraResult $instance @{op='seat.stop'; timeoutMs=45000} 55000
            Assert-Astra ($stop.state -eq 'stopped' -and !$stop.hostPid -and !$stop.sessionId) 'Test seat failed to stop'
            $record.stopped = $true
        }
        Stop-AstraTestInstance $instance
    } catch {
        $record.outcome = 'cleanup_failed'
        throw
    } finally {
        $record.finished = [DateTimeOffset]::Now.ToString('o')
        $record | ConvertTo-Json | Set-Content -LiteralPath "$($instance.StateDir)\live.json"
        "Report in $($instance.StateDir)\live.json"
    }
}
"PASS live seat, UIA, Unicode input, capture, temporary display, uninterrupted connection and job. Verified lock cycle = $($record.lockCycle)"
