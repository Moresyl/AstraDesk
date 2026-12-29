#requires -Version 7.2
# Read-only correlation of viewer outages with Windows UMDF events. Output
# contains timestamps and durations only, never raw event or application logs.
[CmdletBinding()]
param(
    [string]$LogPath = "$env:LOCALAPPDATA\AstraDesk\astradesk.log",
    [DateTime]$Since = (Get-Date).AddHours(-6),
    [ValidateRange(1,10)][int]$WindowSeconds = 4
)
$ErrorActionPreference = 'Stop'
$driverTimes = @()
try {
    $filter = @{
        LogName = 'System'
        ProviderName = 'Microsoft-Windows-DriverFrameworks-UserMode'
        Id = 10121
        StartTime = $Since.AddSeconds(-$WindowSeconds)
    }
    $driverTimes = @(Get-WinEvent -FilterHashtable $filter | Where-Object {
        $_.Properties.Value -match '(?i)\bRdpIdd\.dll\b'
    } | ForEach-Object TimeCreated)
} catch {
    if ($_.FullyQualifiedErrorId -notlike 'NoMatchingEventsFound*') { throw }
}
$timeouts = @()
try {
    $filter = @{
        LogName = 'Application'
        ProviderName = 'Windows Error Reporting'
        Id = 1001
        StartTime = $Since.AddSeconds(-$WindowSeconds)
    }
    $timeouts = @(Get-WinEvent -FilterHashtable $filter | Where-Object {
        $fields = $_.Properties
        $fields.Count -gt 5 -and $fields[2].Value -eq 'LiveKernelEvent' -and $fields[5].Value -eq '141'
    } | ForEach-Object TimeCreated)
} catch {
    if ($_.FullyQualifiedErrorId -notlike 'NoMatchingEventsFound*') { throw }
}

$pending = $null
$format = 'yyyy-MM-dd HH:mm:ss.fff'
foreach ($line in Get-Content -LiteralPath $LogPath -Encoding utf8) {
    if ($line -notmatch '^(\d{4}-\d\d-\d\d \d\d:\d\d:\d\d\.\d{3}) .*?\] (viewer: disconnected|viewer: reconnecting|state: ready|state: stopping|state: stopped|daemon: AstraDesk|daemon: exit)\b') { continue }
    $at = [DateTime]::ParseExact($Matches[1], $format, [Globalization.CultureInfo]::InvariantCulture)
    if ($at -lt $Since) { continue }
    $action = $Matches[2]
    if ($action -eq 'viewer: disconnected') {
        if ($pending) { continue } # One outage may emit several notifications.
        $near = $driverTimes | Where-Object {
            [Math]::Abs(($_ - $at).TotalSeconds) -le $WindowSeconds
        } | Sort-Object { [Math]::Abs(($_ - $at).TotalSeconds) } | Select-Object -First 1
        $timeout = $timeouts | Where-Object {
            [Math]::Abs(($_ - $at).TotalSeconds) -le $WindowSeconds
        } | Select-Object -First 1
        $pending = [pscustomobject]@{
            Disconnected = $at
            RdpIddEvent = [bool]$near
            VideoTimeout141 = [bool]$timeout
            EventOffsetMs = if ($near) { [int]($near - $at).TotalMilliseconds }
            RetryAfterMs = $null
            ReadyAfterMs = $null
        }
    } elseif ($pending) {
        $elapsed = [long]($at - $pending.Disconnected).TotalMilliseconds
        if ($action -eq 'viewer: reconnecting') {
            if ($null -eq $pending.RetryAfterMs) { $pending.RetryAfterMs = $elapsed }
            continue
        }
        if ($action -eq 'state: ready') { $pending.ReadyAfterMs = $elapsed }
        $pending
        $pending = $null
    }
}
if ($pending) { $pending }
