# Run on the release account. Only the public CNG blob belongs in source control.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][ValidatePattern('^(0|[1-9]\d*)\.(0|[1-9]\d*)\.(0|[1-9]\d*)$')][string]$Version,
    [string]$Directory = "$PSScriptRoot\..\build\dist",
    [string]$Output = "$PSScriptRoot\..\updates\windows-x64.json"
)
$ErrorActionPreference = 'Stop'
$file = Get-Item -LiteralPath (Join-Path $Directory "AstraDesk-$Version-windows-x64-setup.exe")
$v = [version]$Version
if ($v.Major -gt 255 -or $v.Minor -gt 255 -or $v.Build -gt 65535 -or $file.Length -gt 64MB -or
    $file.VersionInfo.ProductVersion -ne "$Version.0") { throw 'Unexpected installer version or size.' }
$hash = (Get-FileHash -LiteralPath $file.FullName -Algorithm SHA256).Hash.ToLowerInvariant()
$data = [Text.Encoding]::UTF8.GetBytes((@('AstraDesk/windows-x64', $Version, $file.Length, $hash, '') -join [char]10))
$key = [Security.Cryptography.CngKey]::Open('Moresyl.AstraDesk.Release.v1')
try {
    $public = [Convert]::ToBase64String($key.Export([Security.Cryptography.CngKeyBlobFormat]::EccPublicBlob))
    if ($public -cne (Get-Content -LiteralPath "$PSScriptRoot\..\src\update\release.pub" -Raw).Trim()) {
        throw 'The release key does not match this source tree.'
    }
    $signer = [Security.Cryptography.ECDsaCng]::new($key)
    try {
        $signature = $signer.SignData($data, [Security.Cryptography.HashAlgorithmName]::SHA256)
        if (!$signer.VerifyData($data, $signature, [Security.Cryptography.HashAlgorithmName]::SHA256)) {
            throw 'Signature verification failed.'
        }
        $json = [ordered]@{version=$Version; size=$file.Length; sha256=$hash; signature=[Convert]::ToBase64String($signature)}
        $path = [IO.Path]::GetFullPath($Output)
        [IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($path)) | Out-Null
        [IO.File]::WriteAllText($path, ($json | ConvertTo-Json) + [char]10, [Text.UTF8Encoding]::new($false))
        Write-Output "Signed $Version ($hash)"
    } finally { $signer.Dispose() }
} finally { $key.Dispose() }
