# Development-only test helpers. The shipping executable has no PowerShell dependency.
$ErrorActionPreference = 'Stop'

function Assert-Astra([bool]$Condition, [string]$Message) {
    if (!$Condition) { throw $Message }
}

function Invoke-AstraRpc($Instance, [hashtable]$Request, [int]$TimeoutMs = 8000) {
    $pipe = [IO.Pipes.NamedPipeClientStream]::new('.', "astradesk-control-$($Instance.Channel)",
        [IO.Pipes.PipeDirection]::InOut, [IO.Pipes.PipeOptions]::Asynchronous)
    try {
        $pipe.Connect([Math]::Min($TimeoutMs, 2500))
        $utf8 = [Text.UTF8Encoding]::new($false)
        $bytes = $utf8.GetBytes(($Request | ConvertTo-Json -Compress -Depth 20) + [char]10)
        $pipe.Write($bytes, 0, $bytes.Length)
        $reader = [IO.StreamReader]::new($pipe, $utf8)
        $pending = $reader.ReadLineAsync()
        if (!$pending.Wait($TimeoutMs)) { throw "RPC $($Request.op) timed out" }
        if (!$pending.Result) { throw "RPC $($Request.op) returned no data" }
        return $pending.Result | ConvertFrom-Json -Depth 32
    } finally {
        $pipe.Dispose()
    }
}

function Get-AstraResult($Instance, [hashtable]$Request, [int]$TimeoutMs = 8000) {
    $response = Invoke-AstraRpc $Instance $Request $TimeoutMs
    if (!$response.ok) { throw "RPC $($Request.op) failed ($($response.errorCode)) $($response.error)" }
    return $response.result
}

function Start-AstraTestInstance([string]$Executable, [string]$Root) {
    $exe = (Resolve-Path -LiteralPath $Executable).Path
    $channel = 'qa' + [guid]::NewGuid().ToString('N').Substring(0, 14)
    if (!$Root) { $Root = Join-Path $PSScriptRoot '..\build\qa' }
    $dir = [IO.Directory]::CreateDirectory((Join-Path $Root "state $channel")).FullName
    return Start-AstraTestDaemon $exe $channel $dir
}

function Start-AstraTestDaemon([string]$Exe, [string]$Channel, [string]$Dir) {
    Assert-Astra ($Channel -match '^qa[0-9a-f]{14}$' -and (Split-Path -Leaf $Dir) -ceq "state $Channel") 'Unexpected test profile'
    $s = $null
    $proc = Start-Process -FilePath $exe -ArgumentList "--channel $channel --hidden --state-dir ""$dir""" -WindowStyle Hidden -PassThru -RedirectStandardError "$dir\stderr.txt"
    $instance = [pscustomobject]@{ Exe=$exe; Process=$proc; Channel=$channel; StateDir=$dir }
    try {
        $end = [DateTime]::UtcNow.AddSeconds(15)
        do {
            if ($proc.HasExited) { throw "Daemon exited with $($proc.ExitCode). Inspect $dir" }
            try { $s = Get-AstraResult $instance @{op='status'} 1200 } catch { Start-Sleep -Milliseconds 100 }
        } while (!$s -and [DateTime]::UtcNow -lt $end)
        Assert-Astra ($s.daemonPid -eq $proc.Id -and $s.channel -eq $channel -and $s.stateDir -eq $dir) "Test daemon did not identify itself in $dir"
        Assert-Astra ($s.sessionId -eq 0 -and $s.state -eq 'stopped') 'Expected an empty test instance'
        return $instance
    } catch {
        Stop-AstraTestInstance $instance
        throw
    }
}

function Stop-AstraTestInstance($Instance) {
    if (!$Instance) { return }
    $proc = $Instance.Process
    if (!$proc.HasExited) {
        $s = Get-AstraResult $Instance @{op='status'}
        Assert-Astra ($s.daemonPid -eq $proc.Id -and $s.stateDir -eq $Instance.StateDir) 'Refusing to quit an unrelated daemon'
        $deadline = [DateTime]::UtcNow.AddSeconds(8)
        while ($s.lease.held -or $s.lease.restoring) {
            Assert-Astra ([DateTime]::UtcNow -lt $deadline) 'A test lease is still active'
            Start-Sleep -Milliseconds 100
            $s = Get-AstraResult $Instance @{op='status'}
        }
        try { $null = Get-AstraResult $Instance @{op='quit'} } catch { if (!$proc.WaitForExit(5000)) { throw } }
        Assert-Astra ($proc.WaitForExit(30000)) 'Test daemon did not exit'
    }
    Assert-Astra ($proc.ExitCode -eq 0) "Unexpected exit $($proc.ExitCode) in $($Instance.StateDir)"
    if (Test-Path -LiteralPath "$($Instance.StateDir)\stderr.txt") {
        $asan = Select-String -LiteralPath "$($Instance.StateDir)\stderr.txt" -Pattern 'ERROR: AddressSanitizer'
        Assert-Astra (!$asan) "Sanitizer report in $($Instance.StateDir)"
    }
}
