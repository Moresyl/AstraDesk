#requires -Version 7.2
# Optional .NET 10 SDK test. Does not start a desktop or require a model account.
param(
    [string]$Exe = "$PSScriptRoot\..\build\bin\AstraDesk.exe",
    [ValidateRange(1, 100)][int]$Rounds = 2
)
. "$PSScriptRoot\qa-common.ps1"

$instance = Start-AstraTestInstance $Exe
try {
    $parameters = @($instance.Exe, $instance.Channel, $instance.StateDir, $instance.Process.Id, $Rounds)
    & dotnet run --file "$PSScriptRoot\mcp-lifetime.cs" -- @parameters
    Assert-Astra ($LASTEXITCODE -eq 0) 'MCP client lifetime test failed'
    $after = Get-AstraResult $instance @{op='status'}
    Assert-Astra ($after.daemonPid -eq $instance.Process.Id -and $after.state -eq 'stopped' -and
        !$after.sessionId -and !$after.windowVisible) 'Unexpected change to the test daemon'
} finally {
    try { Stop-AstraTestInstance $instance } finally { $instance.Process.Dispose() }
}
Write-Output "PASS $Rounds client pairs, $($Rounds * 3) status calls, $($Rounds * 2) clean exits"
