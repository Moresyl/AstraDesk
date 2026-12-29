#requires -Version 7.2
# Test a frozen build using only its own named pipes, generated frames and
# fixture processes. Never starts a seat, locks the host or sends user input.
[CmdletBinding()]
param(
    [string]$Exe = "$PSScriptRoot\..\build\asan\bin\AstraDesk.exe",
    [DateTimeOffset]$Until = [DateTimeOffset]::Now.AddMinutes(30),
    [ValidateRange(1,3600)][int]$Interval = 150,
    [ValidateRange(10,10000)][int]$Iterations = 200,
    [switch]$Extended,
    [string]$Root = "$PSScriptRoot\..\build\stress\$([guid]::NewGuid().ToString('N'))"
)
. "$PSScriptRoot\qa-common.ps1"
. "$PSScriptRoot\mcp-common.ps1"

$dir = [IO.Directory]::CreateDirectory($Root).FullName
$snapshot = "$dir\AstraDesk-Stress.exe"
Assert-Astra (!(Test-Path -LiteralPath $snapshot)) 'Choose an unused stress output directory'
$src = (Resolve-Path -LiteralPath $Exe).Path
Copy-Item -LiteralPath $src -Destination $snapshot
Get-ChildItem -LiteralPath (Split-Path $src) -Filter 'clang_rt.asan*_dynamic-x86_64.dll' | Copy-Item -Destination $dir
$summary = [ordered]@{
    started=[DateTimeOffset]::Now.ToString('o'); until=$Until.ToString('o')
    sha256=(Get-FileHash -LiteralPath $snapshot -Algorithm SHA256).Hash
    cycles=0; passed=0; failures=0; selftests=0; connections=0; mcpCalls=0
    extended=[bool]$Extended; modernCalls=0; bridgeCalls=0; payloadMiB=0
    maxHandles=0; maxPrivateMB=0.0; locked=0; unknown=0; completed=$false
}

function Save-StressReport {
    $summary | ConvertTo-Json | Set-Content -LiteralPath "$dir\summary.tmp" -Encoding utf8
    [IO.File]::Move("$dir\summary.tmp", "$dir\summary.json", $true)
}

function Invoke-StressCheck([string]$Mode, [string[]]$Arguments) {
    $cfg = [Diagnostics.ProcessStartInfo]::new($snapshot)
    $cfg.UseShellExecute = $false
    $cfg.CreateNoWindow = $true
    $cfg.RedirectStandardError = $cfg.RedirectStandardOutput = $true
    $cfg.StandardErrorEncoding = $cfg.StandardOutputEncoding = [Text.UTF8Encoding]::new($false)
    $null = $cfg.Environment.Remove('ASTRADESK_TOKEN')
    foreach ($arg in (@('--state-dir',"$dir\isolated fixtures",'--channel',($instance.Channel+'b'),$Mode) + $Arguments)) {
        $cfg.ArgumentList.Add($arg)
    }
    $p = [Diagnostics.Process]::Start($cfg)
    try {
        $output = $p.StandardOutput.ReadToEndAsync()
        $err = $p.StandardError.ReadToEndAsync()
        if (!$p.WaitForExit(90000)) { $p.Kill(); throw "Timeout in $Mode" }
        Assert-Astra ($output.Wait(5000) -and $err.Wait(5000)) "Stream left open in $Mode"
        if ($p.ExitCode -or $err.Result -match 'ERROR: AddressSanitizer') {
            $base = "$dir\$Mode-$($summary.cycles)"
            $err.Result | Set-Content -LiteralPath "$base.err"
            $output.Result | Set-Content -LiteralPath "$base.json"
            throw "$Mode failed with exit code $($p.ExitCode)"
        }
        $data = $output.Result | ConvertFrom-Json -Depth 24
        Assert-Astra ($data.ok) "Invalid $Mode result"
        return $data
    } finally { $p.Dispose() }
}

function Test-StressClient {
    $mcp = Open-TestClient $instance
    try {
        $hello = Invoke-TestMethod $mcp initialize @{protocolVersion='2025-06-18';capabilities=@{};clientInfo=@{name='stress';version='1'}}
        Assert-Astra ($hello.serverInfo.name -eq 'astradesk') 'MCP handshake'
        Send-TestMessage $mcp @{jsonrpc='2.0';method='notifications/initialized'}
        $tools = (Invoke-TestMethod $mcp 'tools/list').tools
        Assert-Astra ($tools.Count -ge 42) 'MCP catalog lost tools'
        $grant = (Invoke-TestTool $mcp lease @{agent='stress';action='acquire';startSeat=$false;ttlSeconds=15}).structuredContent
        Assert-Astra ($grant.granted -and $grant.clientPid -eq $mcp.Id) 'Initial lease'
        $duplicate = Get-AstraResult $instance @{op='lease';agent='stress';action='acquire';startSeat=$false}
        Assert-Astra (!$duplicate.granted -and !$duplicate.token) 'Unexpected second lease'
        for ($i = 0; $i -lt 24; $i++) {
            $s = (Invoke-TestTool $mcp status).structuredContent
            Assert-Astra ($s.daemonPid -eq $instance.Process.Id -and $s.channel -eq $instance.Channel -and
                $s.state -eq 'stopped' -and !$s.hostPid -and !$s.sessionId -and !$s.control -and !$s.sleepInhibited) 'Unexpected seat state'
            $summary.mcpCalls++
        }
        $renew = Invoke-TestTool $mcp lease @{action='renew';ttlSeconds=20}
        Assert-Astra ($renew.structuredContent.ttlSeconds -eq 20) 'Renewal failed'
        if ($summary.cycles % 2 -eq 0) {
            $release = Invoke-TestTool $mcp lease @{action='release'}
            Assert-Astra ($release.structuredContent.released) 'Explicit lease release failed'
        }
        $mcp.StandardInput.Close()
        Assert-Astra ($mcp.WaitForExit(8000) -and !$mcp.ExitCode) 'MCP EOF'
        Assert-Astra ($mcp.StandardError.ReadToEnd() -notmatch 'ERROR: AddressSanitizer') 'MCP sanitizer report'
        Wait-TestRelease $instance
        return $s
    } finally {
        if (!$mcp.HasExited) {
            $mcp.StandardInput.Close()
            if (!$mcp.WaitForExit(5000)) { $mcp.Kill() }
        }
        $mcp.Dispose()
    }
}

function Test-ExtraClients {
    $meta = @{'io.modelcontextprotocol/protocolVersion'='2026-07-28'; 'io.modelcontextprotocol/clientCapabilities'=@{}}
    foreach ($kind in 'mcp','bridge') {
        $command = if ($kind -eq 'mcp') { @('mcp','--only','astradesk_status,astradesk_pixels') }
                   else { @('bridge','jsonl','--only','astradesk_status') }
        $client = Open-TestClient $instance -Command $command
        try {
            if ($kind -eq 'mcp') {
                $discovery = Invoke-TestMethod $client 'server/discover' @{_meta=$meta}
                $catalog = Invoke-TestMethod $client 'tools/list' @{_meta=$meta}
                Assert-Astra ($discovery.ttlMs -gt 0 -and $catalog.cacheScope -eq 'private' -and
                    $catalog.tools.Count -eq 2 -and $catalog.tools.name -contains 'astradesk_pixels' -and
                    $catalog.tools.name -contains 'astradesk_status') 'Modern MCP discovery'
                $response = Invoke-TestMethod $client 'tools/call' @{_meta=$meta;name='astradesk_status';arguments=@{}}
                $s = $response.structuredContent
                $summary.modernCalls++
            } else {
                Send-TestMessage $client @{id='check';name='astradesk_status';arguments=@{}}
                $line = $client.StandardOutput.ReadLineAsync()
                Assert-Astra ($line.Wait(8000) -and $line.Result) 'Bridge timeout'
                $response = $line.Result | ConvertFrom-Json -Depth 32
                Assert-Astra ($response.ok -and $response.reply.id -eq 'check') 'Bridge response'
                $s = $response.reply.result
                $summary.bridgeCalls++
            }
            Assert-Astra ($s.daemonPid -eq $proc.Id -and $s.channel -eq $instance.Channel -and
                $s.state -eq 'stopped' -and !$s.lease.held) 'Profile or lease isolation failed'
        } finally {
            try {
                $client.StandardInput.Close()
                if (!$client.WaitForExit(8000)) { $client.Kill(); throw 'Client shutdown timeout' }
                Assert-Astra (!$client.ExitCode -and $client.StandardError.ReadToEnd() -notmatch 'ERROR: AddressSanitizer') 'Extra client failure'
            } finally { $client.Dispose() }
        }
    }
}

$instance = Start-AstraTestInstance $snapshot $dir
$proc = $instance.Process
$summary.pid = $proc.Id
$summary.channel = $instance.Channel
try {
    do {
        $summary.cycles++
        $timer = [Diagnostics.Stopwatch]::StartNew()
        try {
            $s = Test-StressClient
            if ($s.hostLocked) { $summary.locked++ }
            if (!$s.lockStateKnown) { $summary.unknown++ }
            $tests = Invoke-StressCheck 'selftest' @('--json')
            $summary.selftests += $tests.total
            $options = @('--iterations',"$Iterations",'--frames','2')
            if ($Extended) {
                Test-ExtraClients
                $options += @('--payload-kib','4096')
            }
            $bench = Invoke-StressCheck 'bench' $options
            if ($Extended) {
                Assert-Astra ($bench.payload.ok -and $bench.payload.pipe.samples -eq 2 -and
                    $bench.payload.payloadKiB -eq 4096) 'Missing large message measurements'
                $summary.payloadMiB += 8
            }
            Assert-Astra ($bench.disconnect.samples -eq $Iterations -and $bench.synthetic.ok) 'Stress measurements incomplete'
            $summary.connections += $Iterations * 5
            $proc.Refresh()
            $row = [pscustomobject]@{
                time=[DateTimeOffset]::Now.ToString('o'); cycle=$summary.cycles; locked=$s.hostLocked
                handles=$proc.HandleCount; privateMB=[Math]::Round($proc.PrivateMemorySize64/1MB, 2)
                threads=$proc.Threads.Count; elapsedMs=$timer.ElapsedMilliseconds
                parallelP95Us=$bench.parallel.p95Us; sameFrameUs=$bench.synthetic.same.p50Us
            }
            $row | Export-Csv -LiteralPath "$dir\cycles.csv" -Append
            $summary.maxHandles = [Math]::Max($summary.maxHandles, $row.handles)
            $summary.maxPrivateMB = [Math]::Max([double]$summary.maxPrivateMB, $row.privateMB)
            $summary.last = $row
            $summary.passed++
        } catch {
            $summary.failures++
            "$(Get-Date -Format o) $($_.Exception.Message)" | Add-Content -LiteralPath "$dir\failures.log"
            if ($proc.HasExited -or $summary.failures -ge 3) { throw }
        }
        Save-StressReport
        $left = ($Until - [DateTimeOffset]::Now).TotalMilliseconds
        if ($left -gt 0) { Start-Sleep -Milliseconds ([int][Math]::Min($left, $Interval*1000.0)) }
    } while ([DateTimeOffset]::Now -lt $Until)
} finally {
    try {
        Stop-AstraTestInstance $instance
        $summary.completed = [DateTimeOffset]::Now -ge $Until
    } finally {
        $summary.ended = [DateTimeOffset]::Now.ToString('o')
        Save-StressReport
    }
}
Assert-Astra (!$summary.failures -and $summary.passed) 'Stress check failed'
Get-Content -LiteralPath "$dir\summary.json"
