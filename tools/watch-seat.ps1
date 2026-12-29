#requires -Version 7.2
# Read-only check of an already running AstraDesk seat. Does not create a
# daemon, acquire a lease, send input, lock Windows, or stop the seat.
[CmdletBinding()]
param(
    [string]$Exe = "$PSScriptRoot\..\build\bin\AstraDesk.exe",
    [ValidatePattern('^[a-zA-Z0-9_-]{1,40}$')][string]$Channel = 'main',
    [string]$StateDir,
    [ValidateRange(1,86400)][int]$WatchSeconds = 600,
    [ValidateRange(1,60)][int]$IntervalSeconds = 5,
    [string]$Csv,
    [switch]$RequireLockCycle
)
$ErrorActionPreference = 'Stop'
. "$PSScriptRoot\seat-sample.ps1"

function Read-AstraWatchStatus([switch]$Probe) {
    # Native status also checks executable, process, session and state directory.
    $argv = @('--channel',$Channel,'--json','status')
    if ($StateDir) { $argv += @('--state-dir',$StateDir) }
    if ($Probe) { $argv += '--probe' }
    $out = & $program @argv 2>$null | Out-String
    if ($LASTEXITCODE -ne 0 -or !$out.Trim()) { throw 'Cannot read the specified AstraDesk instance' }
    return $out | ConvertFrom-Json -Depth 32
}

$program = (Resolve-Path -LiteralPath $Exe).Path
if ($StateDir) { $StateDir = (Resolve-Path -LiteralPath $StateDir).Path }
$owner = Read-AstraWatchStatus
if (!$owner.seatReady -or $owner.channel -cne $Channel -or $owner.daemonPid -le 0 -or
    $owner.hostPid -le 0 -or $owner.sessionId -le 0 -or $owner.sessionId -eq [Diagnostics.Process]::GetCurrentProcess().SessionId) {
    throw 'No running child seat in this profile. The watch will not start one.'
}
if (!$Csv) { $Csv = "$PSScriptRoot\..\build\seat-watch-$([guid]::NewGuid().ToString('N')).csv" }
$Csv = [IO.Path]::GetFullPath($Csv)
$null = [IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($Csv))
[IO.File]::Open($Csv,[IO.FileMode]::CreateNew).Dispose()
$watch = [Diagnostics.Stopwatch]::StartNew()
$report = [ordered]@{samples=0; lockedReadbacks=0; transitions=0; failures=0; gaps=0; lockCycle=$false; csv=$Csv}
$cycle = New-AstraLockCycle
$previousMs = 0
do {
    $startMs = $watch.ElapsedMilliseconds
    if ($startMs - $previousMs -gt ($IntervalSeconds+12)*1000) { $report.gaps++ }
    $previousMs = $startMs
    $before = Read-AstraWatchStatus -Probe
    $after = Read-AstraWatchStatus
    $endMs = $watch.ElapsedMilliseconds
    $row = Measure-AstraSeatProbe $owner $before $after ($endMs - $startMs)
    $row | Export-Csv -LiteralPath $Csv -Append -Encoding utf8
    if ($row.elapsedMs -gt 12000) { $report.gaps++ }
    $report.samples++
    Update-AstraLockCycle $cycle $row $startMs $endMs
    $report.lockCycle = $cycle.verified
    if ($row.reason -eq 'ok') {
        if ($row.hostLocked) { $report.lockedReadbacks++ }
    } elseif ($row.reason -eq 'lock_transition') {
        $report.transitions++
    } else {
        $report.failures++
        if ($row.reason -eq 'identity_changed') { break }
    }
    $remaining = $WatchSeconds*1000 - $watch.ElapsedMilliseconds
    if ($remaining -le 0) { break }
    Start-Sleep -Milliseconds ([int][Math]::Min($remaining, $IntervalSeconds*1000.0))
} while ($true)
[pscustomobject]$report
if ($report.failures -or $report.gaps -or $report.transitions -eq $report.samples) {
    throw "Seat observation incomplete or unhealthy. See $Csv"
}
if ($RequireLockCycle -and !$report.lockCycle) {
    throw 'No verified unlocked, locked with fresh heartbeat, then unlocked sequence'
}
