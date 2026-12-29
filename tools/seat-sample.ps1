# Classify a status --probe and a second status bracketing the measured work.
# Use a narrow output schema. The full status also contains user and file data.
function Measure-AstraSeatProbe($Owner, $Before, $After, [long]$ElapsedMs) {
    $probe = $Before.captureProbe
    $reason = 'ok'
    foreach ($s in $Before,$After) {
        if ($s.daemonPid -ne $Owner.daemonPid -or $s.hostPid -ne $Owner.hostPid -or
            $s.sessionId -ne $Owner.sessionId -or $s.channel -cne $Owner.channel) {
            $reason = 'identity_changed'; break
        }
        # A successful recovery between samples is still an interruption.
        if (($s.disconnectCount -isnot [long] -and $s.disconnectCount -isnot [int]) -or
            $s.disconnectCount -lt 0 -or $s.disconnectCount -ne $Owner.disconnectCount -or
            $s.state -cne 'ready' -or $s.connected -isnot [bool] -or !$s.connected -or
            ($s.disconnectedMs -isnot [long] -and $s.disconnectedMs -isnot [int]) -or $s.disconnectedMs -ne 0) {
            $reason = 'viewer_interrupted'; break
        }
        if ($s.lockStateKnown -isnot [bool] -or !$s.lockStateKnown -or $s.hostLocked -isnot [bool] -or
            ($s.lockStateAgeMs -isnot [long] -and $s.lockStateAgeMs -isnot [int]) -or $s.lockStateAgeMs -lt 0) {
            $reason = 'host_lock_unknown'; break
        }
        if ($s.desktopAvailable -isnot [bool] -or !$s.desktopAvailable -or
            $s.seatReady -isnot [bool] -or !$s.seatReady -or $s.seatDesktop -ne 'interactive' -or
            $s.inputDesktopActive -isnot [bool] -or !$s.inputDesktopActive -or
            $s.seatLocked -isnot [bool] -or $s.seatLocked) {
            $reason = 'seat_unavailable'; break
        }
        if (($s.heartbeatAgeMs -isnot [long] -and $s.heartbeatAgeMs -isnot [int]) -or
            $s.heartbeatAgeMs -lt 0 -or $s.heartbeatAgeMs -gt 12000) {
            $reason = 'stale_heartbeat'; break
        }
        if ($s.hostLocked -and ($s.control -isnot [bool] -or $s.control)) { $reason = 'local_control'; break }
        if ($s.sleepInhibited -isnot [bool] -or !$s.sleepInhibited) { $reason = 'no_power_request'; break }
    }
    if ($reason -eq 'ok') {
        if ($probe.ok -isnot [bool] -or !$probe.ok -or $probe.method -notin 'gdi','dxgi' -or $probe.hostPid -ne $Owner.hostPid -or
            $probe.sessionId -ne $Owner.sessionId -or $null -ne $probe.data -or $null -ne $probe.points) {
            $reason = 'probe_failed'
        } elseif ($Before.hostLocked -ne $After.hostLocked -or $After.lockStateAgeMs -lt $Before.lockStateAgeMs -or
            $After.lockStateAgeMs -lt $ElapsedMs) {
            # A lock or unlock inside the sample proves neither state.
            $reason = 'lock_transition'
        }
    }
    [pscustomobject]@{
        time=[DateTimeOffset]::Now.ToString('o'); reason=$reason; hostLocked=$After.hostLocked
        seatDesktop=$After.seatDesktop; heartbeatAgeMs=$After.heartbeatAgeMs
        lockStateAgeMs=$After.lockStateAgeMs; sleepInhibited=$After.sleepInhibited
        connected=$After.connected; reconnectCount=$After.reconnectCount; disconnectCount=$After.disconnectCount
        disconnectedMs=$After.disconnectedMs; desktopAvailable=$After.desktopAvailable
        probeMethod=if ($probe.method -in 'gdi','dxgi') { $probe.method } else { '' }
        elapsedMs=$ElapsedMs
    }
}

# Use monotonic times from a single stopwatch. Never combine an interaction
# from one lock period with heartbeats from another. The active test also
# checks a fresh marker after unlock. The passive watch never generates input.
function New-AstraLockCycle([switch]$RequireInteraction) {
    [pscustomobject]@{
        requireInteraction=$RequireInteraction.IsPresent; seenUnlocked=$false
        lockedAt=$null; interacted=$false; fresh=$false; verified=$false
    }
}

function Update-AstraLockCycle($Cycle, $Row, [long]$StartMs, [long]$EndMs, [switch]$Interaction) {
    if ($Row.reason -ne 'ok') {
        # An unlock during the probe can be confirmed by the next stable
        # unlocked sample. Any other interruption invalidates the candidate.
        if ($Row.reason -ne 'lock_transition' -or $Row.hostLocked) {
            $Cycle.lockedAt = $null
            $Cycle.interacted = $Cycle.fresh = $false
        }
        return
    }
    if (!$Row.hostLocked) {
        if ($Cycle.fresh -and (!$Cycle.requireInteraction -or ($Cycle.interacted -and $Interaction))) {
            $Cycle.verified = $true
        }
        $Cycle.seenUnlocked = $true
        $Cycle.lockedAt = $null
        $Cycle.interacted = $Cycle.fresh = $false
        return
    }
    if (!$Cycle.seenUnlocked) { return }
    if ($null -eq $Cycle.lockedAt -or $Row.lockStateAgeMs -lt ($EndMs - $Cycle.lockedAt)) {
        $Cycle.lockedAt = $EndMs
        $Cycle.interacted = $Cycle.fresh = $false
    } elseif ($Row.heartbeatAgeMs -lt ($StartMs - $Cycle.lockedAt)) {
        $Cycle.fresh = $true
    }
    if ($Interaction) { $Cycle.interacted = $true }
}
