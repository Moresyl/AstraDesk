#requires -Version 7.2
# Read the built MSI and cost disposable scenarios in memory. Never call an
# install sequence, start the setup executable or change the user's profile.
[CmdletBinding()]
param([Parameter(Mandatory)][string]$Msi)
$ErrorActionPreference = 'Stop'
$path = (Resolve-Path -LiteralPath $Msi).Path
$installer = New-Object -ComObject WindowsInstaller.Installer
$installer.UILevel = 2
$db = $installer.OpenDatabase($path, 0)
function Get-MsiField($Object, [string]$Property, $Index) {
    $Object.GetType().InvokeMember($Property, [Reflection.BindingFlags]::GetProperty, $null, $Object, @($Index))
}
function Get-InstallerRows([string]$Query, [int]$Count) {
    $view = $db.OpenView($Query)
    try {
        $null = $view.Execute()
        while ($null -ne ($row = $view.Fetch())) {
            $values = foreach ($i in 1..$Count) { Get-MsiField $row StringData $i }
            Write-Output -NoEnumerate ([string[]]$values)
        }
    } finally { $null = $view.Close() }
}
function Assert-Package([bool]$Check, [string]$Message) {
    if (!$Check) { throw $Message }
}
$components = @{}
foreach ($row in (Get-InstallerRows 'SELECT Component,ComponentId,KeyPath FROM Component' 3)) {
    $components[$row[0]] = $row
}
Assert-Package ($components.Binary[1] -eq '{1AB9EFFF-448D-48EE-A882-D0AB95F68525}' -and
    $components.Binary[2] -ceq 'AppExe') 'Binary registration does not match install_path.h'
$links = @(Get-InstallerRows 'SELECT Shortcut,Directory_,Component_,Target,Icon_,WkDir FROM Shortcut' 6)
Assert-Package ($links.Count -eq 4) 'Expected two theme choices for each shortcut'
foreach ($row in $links) {
    $tile = if ($row[2] -like '*White') { 'AstraDeskWhite.ico' } else { 'AstraDesk.ico' }
    Assert-Package ($row[3] -eq '[#AppExe]' -and $row[4] -eq $tile -and
        $row[5] -eq 'INSTALLFOLDER') "Invalid target or icon on $($row[0])"
    Assert-Package (($row[1] -eq 'DesktopFolder' -and $row[2] -in 'DesktopLink','DesktopWhite') -or
        ($row[1] -eq 'ProgramMenuFolder' -and $row[2] -in 'MenuLink','MenuWhite')) 'Unexpected shortcut component'
}
$ui = @(Get-InstallerRows 'SELECT Action,Condition FROM InstallUISequence ORDER BY Sequence' 2)
$actions = @($ui | ForEach-Object { $_[0] })
Assert-Package ($actions.Contains('ChooseInstall') -and $actions.IndexOf('ChooseInstall') -gt $actions.IndexOf('CostFinalize') -and
    $actions.IndexOf('ChooseInstall') -lt $actions.IndexOf('ExecuteAction')) 'Install choices not available before execution'
$events = @(Get-InstallerRows 'SELECT Dialog_,Control_,Event,Argument,Condition FROM ControlEvent ORDER BY Ordering' 5)
$types = @{}
foreach ($row in (Get-InstallerRows 'SELECT Action,Type FROM CustomAction' 2)) { $types[$row[0]] = [int]$row[1] }
$sequence = @(Get-InstallerRows 'SELECT Action,Condition FROM InstallExecuteSequence ORDER BY Sequence' 2)
function Test-InstallPlan([string]$Name, [hashtable]$Inputs, [string]$Expected, [bool]$Shortcut,
                          [string]$Click = '', [switch]$White) {
    # MSIOPENPACKAGEFLAGS_IGNOREMACHINESTATE avoids applying any installed product state.
    $session = $installer.OpenPackage($path, 1)
    function Set-PlanValue([string]$Key, [string]$Value) {
        $null = $session.GetType().InvokeMember('Property', [Reflection.BindingFlags]::SetProperty, $null, $session, @($Key,$Value))
    }
    function Invoke-CostSteps($Steps) {
        foreach ($step in $Steps) {
            $action = $step[0]
            if ($action -in 'InstallValidate','ChooseInstall') { break }
            # Only Windows costing functions and property assignments. Do not
            # run AppSearch against the live HKCU or execute arbitrary actions.
            if ($action -notin 'CostInitialize','FileCost','CostFinalize' -and $types[$action] -ne 51) { continue }
            if (!$step[1] -or $session.EvaluateCondition($step[1]) -eq 1) {
                Assert-Package ($session.DoAction($action) -eq 1) "$Name failed at $action"
            }
        }
    }
    foreach ($key in $Inputs.Keys) { Set-PlanValue $key $Inputs[$key] }
    if ($Click) {
        Invoke-CostSteps $ui
        Set-PlanValue 'CreateDesktop' $(if ($Click -eq 'on') { '1' } else { '' })
        foreach ($e in $events) {
            if ($e[0] -eq 'ChooseInstall' -and $e[1] -eq 'Install' -and $e[2] -eq '[DESKTOPSHORTCUT]' -and
                $session.EvaluateCondition($e[4]) -eq 1) { Set-PlanValue 'DESKTOPSHORTCUT' $e[3] }
        }
        $value = Get-MsiField $session Property 'DESKTOPSHORTCUT'
        $chosen = Get-MsiField $session Property 'INSTALLFOLDER'
        $null = [Runtime.InteropServices.Marshal]::FinalReleaseComObject($session)
        $session = $installer.OpenPackage($path, 1)
        foreach ($key in $Inputs.Keys) { Set-PlanValue $key $Inputs[$key] }
        Set-PlanValue 'INSTALLFOLDER' $chosen
        Set-PlanValue 'DESKTOPSHORTCUT' $value
    }
    Invoke-CostSteps $sequence
    $target = Get-MsiField $session Property 'INSTALLFOLDER'
    $desktopDark = (Get-MsiField $session ComponentRequestState 'DesktopLink') -eq 3
    $desktopWhite = (Get-MsiField $session ComponentRequestState 'DesktopWhite') -eq 3
    $menuDark = (Get-MsiField $session ComponentRequestState 'MenuLink') -eq 3
    $menuWhite = (Get-MsiField $session ComponentRequestState 'MenuWhite') -eq 3
    Assert-Package ($target -eq $Expected) "$Name installed to unexpected path $target"
    Assert-Package ((Get-MsiField $session Property 'DESKTOPSHORTCUT') -eq [string][int]$Shortcut -and
        $desktopDark -eq ($Shortcut -and !$White) -and $desktopWhite -eq ($Shortcut -and $White)) "$Name incorrect desktop choice"
    Assert-Package ($menuDark -eq (!$White) -and $menuWhite -eq $White.IsPresent) "$Name incorrect Start menu icon"
    Assert-Package ((Get-MsiField $session ComponentRequestState 'Binary') -eq 3 -and
        (Get-MsiField $session ComponentRequestState 'App') -eq 3) "$Name missing application"
    $null = [Runtime.InteropServices.Marshal]::FinalReleaseComObject($session)
    "PASS $Name"
}
$base = [Environment]::GetFolderPath('LocalApplicationData')
$default = "$base\Programs\AstraDesk\app\"
$custom = "$base\AstraDesk 测试\Example App\"
$old = @{PREVIOUSFOLDER=$custom; PREVIOUSDESKTOP='0'}
Test-InstallPlan 'fresh defaults' @{} $default $true
Test-InstallPlan 'legacy upgrade' @{PREVIOUSFOLDER=$default} $default $true
Test-InstallPlan 'silent upgrade remembers opt-out' $old $custom $false
Test-InstallPlan 'explicit install directory' @{INSTALLFOLDER=$custom; PREVIOUSFOLDER=$default} $custom $true
Test-InstallPlan 'explicit shortcut opt-out' @{DESKTOPSHORTCUT='0'} $default $false
Test-InstallPlan 'interactive disable' @{} $default $false off
Test-InstallPlan 'interactive enable' $old $custom $true on
Test-InstallPlan 'dark shell, light apps' @{SYSTEMLIGHT='#0'; APPLIGHT='#1'} $default $true -White
Test-InstallPlan 'light shell, dark apps' @{SYSTEMLIGHT='#1'; APPLIGHT='#0'} $default $true
Test-InstallPlan 'fallback to dark apps' @{APPLIGHT='#0'} $default $true -White
Test-InstallPlan 'dark shell desktop opt-out' @{SYSTEMLIGHT='#0'; DESKTOPSHORTCUT='0'} $default $false -White
Test-InstallPlan 'dark shell upgrade' @{SYSTEMLIGHT='#0'; PREVIOUSFOLDER=$custom} $custom $true -White
