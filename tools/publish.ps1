#requires -Version 7.2
# Local checks only by default. Publish strictly from a signed, committed feed.
[CmdletBinding()]
param([switch]$Publish)
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path -LiteralPath "$PSScriptRoot\..").Path
$repo = 'Moresyl/AstraDesk'
$feed = 'updates/windows-x64.json'
function Invoke-ReleaseCommand {
    $command, $arguments = $args
    & $command @arguments
    if ($LASTEXITCODE) { throw "$command failed ($LASTEXITCODE)" }
}
function Push-ReleaseRefs {
    & git -c credential.helper= -c 'credential.helper=!gh auth git-credential' push --atomic origin @args
    if ($LASTEXITCODE) { throw 'Could not push release refs.' }
}
Push-Location $root
try {
    $manifest = Get-Content -LiteralPath $feed -Raw | ConvertFrom-Json
    $version = $manifest.version
    if ($version -notmatch '^\d+\.\d+\.\d+$') { throw 'Invalid version.' }
    $tag = "v$version"
    $folder = "$root\build\releases\$tag"
    $exe = "$folder\AstraDesk-$version-windows-x64-setup.exe"
    $msi = "$folder\AstraDesk-$version-windows-x64.msi"
    $check = "$root\build\CheckRelease.exe"
    Invoke-ReleaseCommand $check $feed $exe $msi
    $source = git rev-parse --verify "refs/tags/$tag^{commit}"
    if (!$source -or (git branch --show-current) -ne 'main' -or (git status --porcelain) -or
        (git rev-parse HEAD^) -ne $source -or (git diff --name-only $source HEAD) -ne $feed) {
        throw 'Expected clean main with only the signed manifest added after the source tag.'
    }
    if ((git remote get-url --push origin) -cne "https://github.com/$repo.git") { throw 'Unexpected push destination.' }
    $expected = 'Moresyl <85490079+Moresyl@users.noreply.github.com>'
    $authors = @(git log -2 --format='%an <%ae>%n%cn <%ce>')
    if ($authors.Count -ne 4 -or ($authors | Where-Object { $_ -cne $expected })) {
        throw 'Unexpected author or committer for this release.'
    }
    if (!$Publish) { Write-Output "Local checks passed for $tag. No remote changes."; return }
    $login = Invoke-ReleaseCommand gh api user --jq '.login'
    if ($login -cne 'Moresyl') { throw 'Unexpected GitHub identity.' }
    $remote = Invoke-ReleaseCommand gh repo view $repo --json 'nameWithOwner,visibility,viewerPermission' | ConvertFrom-Json
    if ($remote.nameWithOwner -cne $repo -or $remote.visibility -ne 'PUBLIC' -or $remote.viewerPermission -ne 'ADMIN') {
        throw 'Check repository and access.'
    }
    $head = git rev-parse HEAD
    $mainRef = Invoke-ReleaseCommand git -c credential.helper= -c 'credential.helper=!gh auth git-credential' ls-remote origin refs/heads/main
    if (!$mainRef -or ($mainRef -split '\s+')[0] -ne $head) {
        Push-ReleaseRefs ($source + ':refs/heads/main') "refs/tags/$tag"
    }
    function Get-AstraRelease {
        $list = Invoke-ReleaseCommand gh api "repos/$repo/releases?per_page=100" | ConvertFrom-Json
        $list | Where-Object tag_name -eq $tag | Select-Object -First 1
    }
    $release = Get-AstraRelease
    if (!$release) {
        Invoke-ReleaseCommand gh release create $tag $exe $msi --repo $repo --verify-tag --draft --title "AstraDesk $tag" --notes-file "docs/releases/$tag.md"
        $release = Get-AstraRelease
    }
    if (!$release -or $release.assets.Count -ne 2) { throw 'Expected exactly two Windows assets.' }
    foreach ($path in $exe,$msi) {
        $file = Get-Item -LiteralPath $path
        $asset = $release.assets | Where-Object name -ceq $file.Name
        if (!$asset -or $asset.state -ne 'uploaded' -or $asset.size -ne $file.Length -or
            $asset.digest -ne ('sha256:' + (Get-FileHash -LiteralPath $path).Hash)) {
            throw "Digest or size mismatch for $($file.Name)."
        }
    }
    if ($release.draft) {
        Invoke-ReleaseCommand gh release edit $tag --repo $repo --draft=false --latest
    }
    $live = Get-AstraRelease
    if (!$live -or $live.draft -or $live.prerelease) { throw 'Release is not public.' }
    Push-ReleaseRefs 'refs/heads/main:refs/heads/main'
    $test = "$root\build\feed-check\$([guid]::NewGuid().ToString('N'))"
    for ($i = 0; $i -lt 5; $i++) {
        & $check --online $test
        if (!$LASTEXITCODE) { Write-Output $live.html_url; return }
        if ($i -lt 4) { Start-Sleep -Seconds 10 }
    }
    throw 'Published. Live feed verification still pending. Check GitHub availability and caching.'
} finally { Pop-Location }
