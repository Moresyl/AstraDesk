# Passive monitoring of an isolated daemon, with no session creation or real lock commands.
[CmdletBinding()]
param(
    [string]$Exe = "$PSScriptRoot\..\build\bin\AstraDesk.exe",
    [DateTimeOffset]$Until = [DateTimeOffset]::Now.AddHours(1),
    [ValidateRange(2, 3600)][int]$Interval = 30,
    [string]$Root = "$PSScriptRoot\..\build\soak\$([guid]::NewGuid().ToString('N'))"
)

. "$PSScriptRoot\qa-common.ps1"

$rootDir = [IO.Directory]::CreateDirectory($Root).FullName
$snapshot = Join-Path $rootDir 'AstraDesk-Soak.exe'
Assert-Astra (!(Test-Path -LiteralPath $snapshot) -and !(Test-Path -LiteralPath "$rootDir\samples.csv")) 'Choose an unused soak output directory'
Copy-Item -LiteralPath $Exe -Destination $snapshot
$runtime = Join-Path (Split-Path -Parent $Exe) 'clang_rt.asan_dynamic-x86_64.dll'
if (Test-Path -LiteralPath $runtime) { Copy-Item -LiteralPath $runtime -Destination $rootDir }
$instance = Start-AstraTestInstance $snapshot $rootDir
$proc = $instance.Process
$summary = [ordered]@{
    started = [DateTimeOffset]::Now.ToString('o')
    until = $Until.ToString('o')
    sha256 = (Get-FileHash -LiteralPath $snapshot -Algorithm SHA256).Hash
    pid = $proc.Id
    channel = $instance.Channel
    samples = 0
    locked = 0
    unknown = 0
    failures = 0
    maxLatencyMs = 0
    maxHandles = 0
    maxPrivateMB = 0
    completed = $false
}
$summaryFile = Join-Path $rootDir 'summary.json'
function Write-AstraSummary {
    $summary | ConvertTo-Json | Set-Content -LiteralPath "$summaryFile.new" -Encoding utf8
    [IO.File]::Move("$summaryFile.new", $summaryFile, $true)
}

try {
    while ([DateTimeOffset]::Now -lt $Until) {
        try {
            $timer = [Diagnostics.Stopwatch]::StartNew()
            $s = Get-AstraResult $instance @{op='status'}
            $ms = $timer.ElapsedMilliseconds
            Assert-Astra ($s.daemonPid -eq $proc.Id -and $s.channel -eq $instance.Channel) 'Identity changed'
            Assert-Astra (!$s.control -and !$s.sleepInhibited -and $s.state -eq 'stopped' -and !$s.hostPid) 'Unexpected seat or input'
            if (!$s.lockStateKnown) { $summary.unknown++ }
            if ($s.hostLocked) { $summary.locked++ }
            $proc.Refresh()
            $row = [pscustomobject]@{
                time = [DateTimeOffset]::Now.ToString('o')
                locked = $s.hostLocked
                known = $s.lockStateKnown
                latencyMs = $ms
                handles = $proc.HandleCount
                threads = $proc.Threads.Count
                privateMB = [Math]::Round($proc.PrivateMemorySize64 / 1MB, 2)
                cpuSeconds = [Math]::Round($proc.TotalProcessorTime.TotalSeconds, 3)
            }
            $row | Export-Csv -LiteralPath "$rootDir\samples.csv" -Append
            $summary.samples++
            $summary.maxLatencyMs = [Math]::Max([long]$summary.maxLatencyMs, [long]$ms)
            $summary.maxHandles = [Math]::Max($summary.maxHandles, $row.handles)
            $summary.maxPrivateMB = [Math]::Max([double]$summary.maxPrivateMB, $row.privateMB)
            $summary.last = $row
        } catch {
            $summary.failures++
            "$(Get-Date -Format o) $($_.Exception.Message)" | Add-Content -LiteralPath "$rootDir\failures.log"
            if ($proc.HasExited) { throw }
        }
        Write-AstraSummary
        $left = ($Until - [DateTimeOffset]::Now).TotalMilliseconds
        if ($left -gt 0) { Start-Sleep -Milliseconds ([int][Math]::Min($left, 1000.0 * $Interval)) }
    }
} finally {
    Stop-AstraTestInstance $instance
    $summary.completed = [DateTimeOffset]::Now -ge $Until
    $summary.ended = [DateTimeOffset]::Now.ToString('o')
    Write-AstraSummary
}
Assert-Astra ($summary.failures -eq 0 -and $summary.samples -gt 0) 'See the soak test report'
Get-Content -LiteralPath $summaryFile
