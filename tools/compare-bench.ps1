#requires -Version 7.2
# Paired measurements of synthetic frames and private loopback pipes. The
# first pair warms both binaries. Alternate the order to reduce timing bias.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Before,
    [string]$Exe = "$PSScriptRoot\..\build\bin\AstraDesk.exe",
    [string]$Root = "$PSScriptRoot\..\build\compare\$([guid]::NewGuid().ToString('N'))",
    [ValidateRange(3,100)][int]$Runs = 7,
    [ValidateRange(100,10000)][int]$Iterations = 1000,
    [ValidateRange(3,100)][int]$Frames = 12,
    [ValidateRange(1,16384)][int]$PayloadKiB = 4096
)
$ErrorActionPreference = 'Stop'
$dir = [IO.Directory]::CreateDirectory($Root).FullName
$targets = @{before=(Resolve-Path -LiteralPath $Before).Path; after=(Resolve-Path -LiteralPath $Exe).Path}
$hashes = @{}
foreach ($key in $targets.Keys) { $hashes[$key] = (Get-FileHash -LiteralPath $targets[$key]).Hash }
$measurements = foreach ($round in 0..$Runs) {
    $order = if ($round % 2) { 'after','before' } else { 'before','after' }
    foreach ($key in $order) {
        $channel = 'qa' + [guid]::NewGuid().ToString('N')
        $file = "$dir\$key-$round.json"
        & $targets[$key] --channel $channel --state-dir "$dir\$key" bench --iterations $Iterations --frames $Frames --payload-kib $PayloadKiB |
            Set-Content -LiteralPath $file -Encoding utf8
        if ($LASTEXITCODE) { throw "Benchmark exited with $LASTEXITCODE. See $file" }
        $bench = Get-Content -LiteralPath $file -Raw | ConvertFrom-Json
        if (!$bench.ok -or !$bench.payload.ok -or $bench.payload.payloadKiB -ne $PayloadKiB -or
            $bench.payload.pipe.samples -ne $Frames -or $bench.parallel.samples -ne $Iterations) {
            throw "Invalid benchmark output in $file"
        }
        if (!$round) { continue }
        foreach ($name in 'pipe','parallel','disconnect','payload.dump','payload.parse','payload.pipe',
            'synthetic.png','synthetic.jpeg','synthetic.jpeg960','synthetic.region640','synthetic.same',
            'synthetic.sameRegion','synthetic.points64') {
            $item = $bench
            foreach ($part in $name.Split('.')) { $item = $item.$part }
            if (!$item.samples -or $item.p50Us -le 0 -or $item.failures) { throw "Invalid metric $name in $file" }
            [pscustomobject]@{metric=$name; build=$key; round=$round; p50Us=$item.p50Us; p95Us=$item.p95Us}
        }
    }
}
function Get-RunMedian([double[]]$Values) {
    [array]::Sort($Values)
    $mid = $Values.Length -shr 1
    if ($Values.Length % 2) { return $Values[$mid] }
    return ($Values[$mid-1] + $Values[$mid]) / 2
}
$metrics = foreach ($group in ($measurements | Group-Object metric)) {
    $a = $group.Group | Where-Object build -eq before
    $b = $group.Group | Where-Object build -eq after
    $t0 = Get-RunMedian $a.p50Us
    $t1 = Get-RunMedian $b.p50Us
    [pscustomobject]@{
        metric = $group.Name
        beforeUs = $t0
        afterUs = $t1
        changePct = [math]::Round(100 * ($t1 / $t0 - 1), 1)
        beforeP95Us = Get-RunMedian $a.p95Us
        afterP95Us = Get-RunMedian $b.p95Us
    }
}
foreach ($key in $targets.Keys) {
    if ($hashes[$key] -ne (Get-FileHash -LiteralPath $targets[$key]).Hash) { throw "Binary changed during trial ($key)" }
}
[ordered]@{sha256=$hashes; runs=$Runs; iterations=$Iterations; frames=$Frames; payloadKiB=$PayloadKiB; metrics=$metrics} |
    ConvertTo-Json -Depth 5 | Set-Content -LiteralPath "$dir\comparison.json" -Encoding utf8
$metrics | Format-Table -AutoSize
