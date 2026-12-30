#requires -Version 7.2
# Windows x64 release. Requires VS Build Tools, Ninja and WiX 5 on PATH.
[CmdletBinding()]
param([string]$OutputDirectory = "$PSScriptRoot\..\build\dist")
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path -LiteralPath "$PSScriptRoot\..").Path
$build = if ($env:ASTRADESK_BUILD_DIR) { [IO.Path]::GetFullPath($env:ASTRADESK_BUILD_DIR) } else { "$root\build" }
$target = $env:ASTRADESK_BUILD_TARGET
try {
    $env:ASTRADESK_BUILD_TARGET = 'AstraDesk'
    & "$PSScriptRoot\build.cmd" Release -DASTRADESK_WERROR=ON
    if ($LASTEXITCODE) { throw 'Release build failed.' }
    $app = Get-Item -LiteralPath "$build\bin\AstraDesk.exe"
    if ($app.VersionInfo.ProductVersion -notmatch '^(\d+\.\d+\.\d+)\.0$') { throw 'Invalid version.' }
    $version = $Matches[1]
    $msi = "$build\AstraDesk.msi"
    & wix build -arch x64 -d "Version=$version" -d "Exe=$($app.FullName)" -d "Icon=$root\resources\AstraDesk.ico" `
        -d "WhiteIcon=$root\resources\AstraDeskWhite.ico" -pdbtype none -o $msi "$root\packaging\AstraDesk.wxs"
    if ($LASTEXITCODE) { throw 'WiX build failed.' }
    & pwsh -NoProfile -NonInteractive -File "$PSScriptRoot\verify-package.ps1" -Msi $msi
    if ($LASTEXITCODE) { throw 'MSI install plan verification failed.' }
    $env:ASTRADESK_BUILD_TARGET = 'AstraDeskSetup'
    & "$PSScriptRoot\build.cmd" Release -DASTRADESK_WERROR=ON
    if ($LASTEXITCODE) { throw 'Setup build failed.' }
    $dest = [IO.Directory]::CreateDirectory($OutputDirectory).FullName
    $base = Join-Path $dest "AstraDesk-$version-windows-x64"
    Copy-Item -LiteralPath $msi -Destination "$base.msi" -Force
    Copy-Item -LiteralPath "$build\bin\AstraDeskSetup.exe" -Destination "$base-setup.exe" -Force
    Get-FileHash -LiteralPath "$base-setup.exe","$base.msi" | Format-List Path,Hash
} finally { $env:ASTRADESK_BUILD_TARGET = $target }
