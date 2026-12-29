#requires -Version 7.2
# Status calls only. ASan options apply to a throwaway child, never to overnight tests.
[CmdletBinding()]
param(
    [string]$Release = "$PSScriptRoot\..\build\bin\AstraDesk.exe",
    [string]$Asan = "$PSScriptRoot\..\build\asan\bin\AstraDesk.exe",
    [ValidateRange(500,100000)][int]$Calls = 8000,
    [string]$Root = "$PSScriptRoot\..\build\memory-probes"
)
. "$PSScriptRoot\qa-common.ps1"
$dest = [IO.Directory]::CreateDirectory($Root).FullName
$previous = $env:ASAN_OPTIONS
$rows = foreach ($mode in 'release','asan','small-quarantine') {
    $exe = if ($mode -eq 'release') { $Release } else { $Asan }
    try {
        if ($mode -eq 'small-quarantine') { $env:ASAN_OPTIONS = 'quarantine_size_mb=8:thread_local_quarantine_size_kb=64' }
        $instance = Start-AstraTestInstance $exe $dest
    } finally { $env:ASAN_OPTIONS = $previous }
    try {
        $proc = $instance.Process
        for ($i = 0; $i -le $Calls; $i++) {
            if ($i -gt 0) {
                $s = Get-AstraResult $instance @{op='status'}
                Assert-Astra ($s.daemonPid -eq $proc.Id -and $s.state -eq 'stopped') 'Wrong process or state'
            }
            if ($i % 500 -eq 0 -or $i -eq $Calls) {
                $proc.Refresh()
                [pscustomobject]@{
                    mode=$mode; calls=$i; handles=$proc.HandleCount
                    MB=[math]::Round($proc.PrivateMemorySize64/1MB,2); WS=[math]::Round($proc.WorkingSet64/1MB,1)
                }
            }
        }
    } finally { Stop-AstraTestInstance $instance }
}
$rows | Export-Csv -LiteralPath "$dest\status-memory.csv"
$rows | Format-Table
