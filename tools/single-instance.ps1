#requires -Version 7.2
# Exercise racing launches in a disposable profile. A fake window owner
# receives foreground requests so this test never needs to steal focus.
param([string]$Exe = "$PSScriptRoot\..\build\bin\AstraDesk.exe")
. "$PSScriptRoot\qa-common.ps1"
$exe = (Resolve-Path -LiteralPath $Exe).Path
$channel = 'qa' + [guid]::NewGuid().ToString('N').Substring(0, 14)
$dir = [IO.Directory]::CreateDirectory("$PSScriptRoot\..\build\qa\state $channel").FullName
$copy = "$dir\AstraDesk-Other.exe"
Copy-Item -LiteralPath $exe -Destination $copy
Get-ChildItem -LiteralPath (Split-Path $exe) -Filter 'clang_rt.asan*_dynamic-x86_64.dll' | Copy-Item -Destination $dir
'{"showWindow":false}' | Set-Content -LiteralPath "$dir\config.json" -Encoding utf8

function Start-IsolatedLaunch([string]$Target, [string]$Mode, [string]$Name = $channel, [string]$Profile = $dir) {
    $flags = "--channel $Name --state-dir ""$Profile"" $Mode"
    Start-Process -FilePath $Target -ArgumentList $flags -WindowStyle Hidden -PassThru
}
$name = "Local\AstraDesk.Daemon.$channel"
$created = $false
$owner = [Threading.Mutex]::new($true, $name, [ref]$created)
Assert-Astra $created 'Unexpected pre-existing test mutex'
$signal = [Threading.EventWaitHandle]::new($false, [Threading.EventResetMode]::AutoReset, "$name.Activate")
try {
    foreach ($alias in $channel, $channel.ToUpperInvariant()) {
        foreach ($mode in '--hidden','--minimized','','','--tray') {
            $launch = Start-IsolatedLaunch $copy $mode $alias
            try {
                Assert-Astra ($launch.WaitForExit(5000) -and !$launch.ExitCode) "Repeated launch failed ($alias $mode)"
                Assert-Astra ($signal.WaitOne(0) -eq (!$mode)) "Unexpected window activation ($alias $mode)"
            } finally {
                $launch.Dispose()
            }
        }
    }
} finally {
    $signal.Dispose()
    $owner.ReleaseMutex()
    $owner.Dispose()
}

$children = @()
$instance = [pscustomobject]@{ Exe=$exe; Channel=$channel; StateDir=$dir; Process=$null }
try {
    foreach ($i in 0..11) {
        $children += Start-IsolatedLaunch @($exe,$copy)[$i % 2] '--hidden'
    }
    $end = [DateTime]::UtcNow.AddSeconds(15)
    do {
        try { $s = Get-AstraResult $instance @{op='status'} 1000 } catch { Start-Sleep -Milliseconds 100 }
    } while (!$s -and [DateTime]::UtcNow -lt $end)
    Assert-Astra ($s.channel -eq $channel -and $s.stateDir -eq $dir -and
        $s.daemonPid -in $children.Id) 'No unique owner of the test profile'
    $instance.Process = $children | Where-Object Id -eq $s.daemonPid
    foreach ($child in $children) {
        if ($child.Id -ne $s.daemonPid) {
            Assert-Astra ($child.WaitForExit(5000) -and !$child.ExitCode) "Duplicate $($child.Id) did not exit normally"
        }
    }
    # An unrelated directory must not mask a collision on a case-insensitive pipe.
    $otherDir = [IO.Directory]::CreateDirectory("$dir other").FullName
    $repeat = Start-IsolatedLaunch $copy '--hidden' $channel.ToUpperInvariant() $otherDir
    try {
        Assert-Astra ($repeat.WaitForExit(5000) -and !$repeat.ExitCode) 'Channel casing caused a second startup'
    } finally {
        $repeat.Dispose()
    }
    # A second channel does not make a shared settings directory independent.
    # Use a trailing separator so comparing command-line strings isn't sufficient.
    $other = 'qa' + [guid]::NewGuid().ToString('N').Substring(0, 14)
    $repeat = Start-Process -FilePath $copy -ArgumentList "--channel $other --hidden --state-dir ""$dir/""" -WindowStyle Hidden -PassThru
    try {
        if (!$repeat.WaitForExit(5000)) {
            $duplicate = [pscustomobject]@{ Exe=$copy; Channel=$other; StateDir=$dir; Process=$repeat }
            $status = Get-AstraResult $duplicate @{op='status'}
            Assert-Astra ($status.daemonPid -eq $repeat.Id -and $status.channel -eq $other -and
                [IO.Path]::TrimEndingDirectorySeparator($status.stateDir) -eq $dir -and
                !$status.sessionId -and $status.state -eq 'stopped') 'Unexpected owner of the alternate test channel'
            $duplicate.StateDir = $status.stateDir
            Stop-AstraTestInstance $duplicate
            throw 'Two daemons opened the same profile on different channels'
        }
        Assert-Astra (!$repeat.ExitCode) 'Duplicate using a shared directory did not exit normally'
    } finally {
        $repeat.Dispose()
    }
    $s2 = Get-AstraResult $instance @{op='status'}
    Assert-Astra (!$s2.windowVisible -and !$s2.sessionId -and $s2.state -eq 'stopped' -and
        $s2.daemonPid -eq $s.daemonPid) 'A duplicate changed the primary window or session'
} finally {
    if ($instance.Process) { Stop-AstraTestInstance $instance }
    foreach ($child in $children) { $child.Dispose() }
}

# Race the directory claim without a shared channel mutex or an existing owner.
# Each process has its own pipe, so we can verify and clean up even on failure.
$contenders = @()
$ownerStatus = $null
try {
    foreach ($i in 0..11) {
        $id = 'qa' + [guid]::NewGuid().ToString('N').Substring(0, 14)
        $target = @($exe,$copy)[$i % 2]
        $alias = if ($i % 3) { $dir } else { "$dir/" }
        $proc = Start-Process -FilePath $target -WindowStyle Hidden -PassThru -ArgumentList `
            "--channel $id --hidden --state-dir ""$alias"""
        $contenders += [pscustomobject]@{ Exe=$target; Channel=$id; StateDir=$dir; Process=$proc }
    }
    $end = [DateTime]::UtcNow.AddSeconds(15)
    do {
        $alive = @($contenders | Where-Object { !$_.Process.HasExited })
        if ($alive.Count -eq 1) {
            try {
                $ownerStatus = Get-AstraResult $alive[0] @{op='status'} 1000
                break
            } catch { }
        }
        Start-Sleep -Milliseconds 100
    } while ($alive.Count -and [DateTime]::UtcNow -lt $end)
    Assert-Astra ($alive.Count -eq 1 -and $ownerStatus.daemonPid -eq $alive[0].Process.Id) `
        'Concurrent channels did not elect one profile owner'
    foreach ($candidate in $contenders) {
        if ($candidate.Process.Id -ne $ownerStatus.daemonPid) {
            Assert-Astra ($candidate.Process.ExitCode -eq 0) "Channel $($candidate.Channel) failed to exit normally"
        }
    }
} finally {
    foreach ($candidate in $contenders) {
        try {
            if (!$candidate.Process.HasExited) {
                $status = Get-AstraResult $candidate @{op='status'}
                Assert-Astra ($status.daemonPid -eq $candidate.Process.Id -and
                    $status.channel -eq $candidate.Channel -and
                    [IO.Path]::TrimEndingDirectorySeparator($status.stateDir) -eq $dir -and
                    !$status.windowVisible -and !$status.sessionId -and $status.state -eq 'stopped') `
                    'Unexpected owner or session during the profile race'
                $candidate.StateDir = $status.stateDir
                Stop-AstraTestInstance $candidate
            }
        } finally {
            $candidate.Process.Dispose()
        }
    }
}

# Neither the channel nor the directory claim should outlive the owner.
$next = Start-AstraTestDaemon $copy $channel $dir
try { Stop-AstraTestInstance $next } finally { $next.Process.Dispose() }
'PASS foreground signal, silent repeats, case aliases, 12 same-channel and 12 cross-channel launches from two paths, shared-directory exclusion and restart'
