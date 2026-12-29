#Requires -Version 7.2
param([string]$Exe = "$PSScriptRoot\..\build\bin\AstraDesk.exe")
. "$PSScriptRoot\qa-common.ps1"

$instance = Start-AstraTestInstance $Exe
try {
    $first = Get-AstraResult $instance @{op='lease';action='acquire';agent='test-a';startSeat=$false;ttlSeconds=10}
    Assert-Astra ($first.granted -and $first.token -and !$first.clientPid) 'Expected an unbound lease'
    Start-Sleep -Milliseconds 1800
    $renewal = Get-AstraResult $instance @{op='lease';action='renew';agent='test-a';token=$first.token;ttlSeconds=10}
    Assert-Astra ($renewal.expiresAt -gt $first.expiresAt -and $renewal.token -ceq $first.token) 'Renewal did not extend the same lease'

    $clock = [Diagnostics.Stopwatch]::StartNew()
    $next = Get-AstraResult $instance @{op='lease';action='acquire';agent='test-b';startSeat=$false;ttlSeconds=10;waitMs=16000} 22000
    $clock.Stop()
    Assert-Astra ($next.granted -and $next.token -and $next.token -cne $first.token) 'Contender did not get a new lease'
    Assert-Astra ($next.acquiredAt -ge $renewal.expiresAt -and $next.acquiredAt -lt ($renewal.expiresAt + 5000)) 'Lease handoff missed the renewed deadline'
    $stale = Invoke-AstraRpc $instance @{op='lease';action='release';agent='test-a';token=$first.token}
    Assert-Astra (!$stale.ok -and $stale.errorCode -eq 'lease_mismatch') 'Old owner released a new lease'
    $state = Get-AstraResult $instance @{op='status'}
    Assert-Astra ($state.lease.agent -eq 'test-b' -and $state.sessionId -eq 0 -and $state.state -eq 'stopped') 'Unexpected ownership or seat activity'
    Write-Host "PASS lease renewal, expiry and handoff ($($clock.ElapsedMilliseconds) ms)"
} finally {
    try {
        foreach ($lease in $next, $first) {
            if ($lease.granted) {
                $null = Invoke-AstraRpc $instance @{op='lease';action='release';agent=$lease.agent;token=$lease.token}
            }
        }
    } finally {
        Stop-AstraTestInstance $instance
    }
}
