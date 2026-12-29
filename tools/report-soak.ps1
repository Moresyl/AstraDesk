#requires -Version 7.2
# Cross-check the saved summaries with their frozen executables and CSV samples.
# Never connects to a running application or reads user desktop data.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string[]]$Root,
    [string]$Archive,
    [string]$Asan,
    [string]$ClientWatchCsv,
    [string]$Output,
    [switch]$AllowRunning
)
. "$PSScriptRoot\qa-common.ps1"

function Get-PackageExecutableHash([string]$Path) {
    $archivePath = (Resolve-Path -LiteralPath $Path).Path
    $expected = ((Get-Content -LiteralPath "$archivePath.sha256" -TotalCount 1) -split '\s+')[0]
    Assert-Astra ($expected -eq (Get-FileHash -LiteralPath $archivePath).Hash) 'Archive SHA-256 mismatch'
    $zip = [IO.Compression.ZipFile]::OpenRead($archivePath)
    try {
        $entry = $zip.GetEntry('AstraDesk.exe')
        Assert-Astra ($null -ne $entry) 'Missing AstraDesk.exe'
        $stream = $entry.Open()
        $sha = [Security.Cryptography.SHA256]::Create()
        try { return [Convert]::ToHexString($sha.ComputeHash($stream)) }
        finally { $stream.Dispose(); $sha.Dispose() }
    } finally { $zip.Dispose() }
}

function Get-VerifiedSamples([string]$Path) {
    $dir = (Resolve-Path -LiteralPath $Path).Path
    $s = Get-Content -LiteralPath "$dir\summary.json" -Raw | ConvertFrom-Json
    $sha = (Get-FileHash -LiteralPath "$dir\AstraDesk.exe").Hash
    Assert-Astra ($s.sha256 -eq $sha) "Frozen executable mismatch in $dir"
    Assert-Astra ($s.completed -or $AllowRunning) "Incomplete run in $dir"
    Assert-Astra ($s.failures -eq 0 -and !(Test-Path -LiteralPath "$dir\failures.log")) "Failed checks in $dir"
    $passive = $null -ne $s.samples
    $csv = if ($passive) { 'samples.csv' } else { 'cycles.csv' }
    $count = if ($passive) { $s.samples } else { $s.cycles }
    $rows = @(Import-Csv -LiteralPath "$dir\$csv")
    # An active writer appends the next row before replacing the summary.
    if (!$s.completed -and $rows.Count -gt $count) { $rows = @($rows | Select-Object -First $count) }
    Assert-Astra ($count -gt 0 -and $rows.Count -eq $count) "CSV row count mismatch in $dir"
    Assert-Astra ($s.locked -eq @($rows | Where-Object locked -eq 'True').Count) "Lock samples mismatch in $dir"
    $handles = ($rows | Measure-Object handles -Maximum).Maximum
    $private = ($rows | Measure-Object privateMB -Maximum).Maximum
    Assert-Astra ($s.maxHandles -eq $handles -and $s.maxPrivateMB -eq $private) "Resource maxima mismatch in $dir"
    Assert-Astra ($s.last.handles -eq $rows[-1].handles -and $s.last.privateMB -eq $rows[-1].privateMB) "Last sample mismatch in $dir"
    if ($passive) {
        Assert-Astra ($s.unknown -eq @($rows | Where-Object known -ne 'True').Count -and
            $s.maxLatencyMs -eq ($rows | Measure-Object latencyMs -Maximum).Maximum) "Status sample mismatch in $dir"
    } else {
        Assert-Astra ($s.passed -eq $count -and $s.mcpCalls -eq 24*$count -and $s.connections -gt 0 -and
            $s.selftests -ge $count -and $s.connections % (5*$count) -eq 0 -and $s.selftests % $count -eq 0) "Cycle totals mismatch in $dir"
        for ($j=0; $j -lt $count; $j++) {
            Assert-Astra ([int]$rows[$j].cycle -eq ($j+1)) "CSV cycle order mismatch in $dir"
        }
        if ($s.extended) {
            Assert-Astra ($s.modernCalls -eq $count -and $s.bridgeCalls -eq $count -and
                $s.payloadMiB -eq 8*$count) "Extended coverage mismatch in $dir"
        }
    }
    $start = [DateTimeOffset]$s.started
    $end = if ($s.completed) { [DateTimeOffset]$s.ended } else { [DateTimeOffset]$s.last.time }
    Assert-Astra ($end -ge $start -and (!$s.completed -or $end -ge [DateTimeOffset]$s.until)) "Short run in $dir"
    $kind = if ($sha -eq $archiveHash) { '便携版' } elseif ($sha -eq $asanHash) { '指定 ASan' }
        elseif (Test-Path -LiteralPath "$dir\clang_rt.asan_dynamic-x86_64.dll") { '其他 ASan' } else { '其他构建' }
    $stage = if ($s.completed) { '完成' } else { '运行中' }
    $activity = if ($passive) { '状态采样' } elseif ($s.extended) { '扩展压力' } else { '压力' }
    [pscustomobject]@{
        Hash=$sha; Build=$kind; Activity=$activity; State=$stage; Completed=$s.completed
        Start=$start; End=$end; Count=$count; Locked=$s.locked; Unknown=$s.unknown; Failures=$s.failures
        Cycles=[long]$s.cycles; Selftests=[long]$s.selftests; Connections=[long]$s.connections
        StatusCalls=[long]$s.mcpCalls; Modern=[long]$s.modernCalls; Bridge=[long]$s.bridgeCalls; PayloadMiB=[long]$s.payloadMiB
        Handles=$handles; PeakMiB=$private; LastMiB=$s.last.privateMB; MaxStatusMs=$s.maxLatencyMs
    }
}

$archiveHash = if ($Archive) { Get-PackageExecutableHash $Archive }
$asanHash = if ($Asan) { (Get-FileHash -LiteralPath $Asan).Hash }
$results = @($Root | ForEach-Object { Get-VerifiedSamples $_ } | Sort-Object Start)
if ($Archive) { Assert-Astra ($results.Hash -contains $archiveHash) 'No test of the packaged executable' }
if ($Asan) { Assert-Astra ($results.Hash -contains $asanHash) 'No test of the specified ASan executable' }
$unique = @($Root | ForEach-Object { (Resolve-Path -LiteralPath $_).Path } | Sort-Object -Unique)
Assert-Astra ($results.Count -gt 0 -and $unique.Count -eq $results.Count) 'Duplicate or missing run'
if ($ClientWatchCsv) {
    $samples = @(Import-Csv -LiteralPath $ClientWatchCsv)
    $n = $samples.Count
    Assert-Astra ($n -gt 0 -and @($samples.codexPid | Sort-Object -Unique).Count -eq 1 -and
        @($samples.sha256 | Sort-Object -Unique).Count -eq 1) 'Mixed or missing Codex session'
    if ($Archive) { Assert-Astra ($samples[0].sha256 -eq $archiveHash) 'Codex used a different executable' }
    $durations = @(
        for ($k=0; $k -lt $n; $k++) {
            $item = $samples[$k]
            Assert-Astra ([int]$item.index -eq $k+1 -and $item.tools -eq '3' -and [int]$item.daemonPid -gt 0 -and
                $item.restarted -in 'True','False' -and $item.known -in 'True','False' -and $item.locked -in 'True','False') 'Invalid Codex watch sample'
            if ($k -gt 0 -and $item.restarted -eq 'False') {
                Assert-Astra ($samples[$k-1].daemonPid -eq $item.daemonPid) 'Unexpected daemon replacement'
            }
            [double]$item.latencyMs
        }
    ) | Sort-Object
    $p50 = @($durations)[[Math]::Ceiling($n*0.5)-1]
    $p95 = @($durations)[[Math]::Ceiling($n*0.95)-1]
    $restarts = @($samples | Where-Object restarted -eq 'True').Count
    $locked = @($samples | Where-Object locked -eq 'True').Count
    $from = ([DateTimeOffset]$samples[0].time).ToString('MM-dd HH:mm:ss')
    $to = ([DateTimeOffset]$samples[-1].time).ToString('MM-dd HH:mm:ss')
}
if ($Output) {
    $lines = @(
        '# AstraDesk 长时间运行记录'
        ''
        "生成时间 $([DateTimeOffset]::Now.ToString('yyyy-MM-dd HH:mm:ss zzz'))。时间使用本机时区。"
        ''
        '## 各次运行'
        ''
        '| 测试文件 SHA-256 前 12 位 | 构建 | 类型 | 开始 | 结束或最近采样 | 状态 | 样本或轮数 | 失败 | 主机锁屏样本 | 锁屏状态未知 |'
        '|---|---|---|---|---|---|---:|---:|---:|---:|'
        foreach ($r in $results) {
            $period = 'MM-dd HH:mm:ss'
            "| $($r.Hash.Substring(0,12)) | $($r.Build) | $($r.Activity) | $($r.Start.ToString($period)) | $($r.End.ToString($period)) | $($r.State) | $($r.Count) | $($r.Failures) | $($r.Locked) | $($r.Unknown) |"
        }
        ''
        '## 压力覆盖与守护进程资源'
        ''
        '| 文件 | 自检组次 | 管道连接 | MCP 状态调用 | 新版 MCP | JSONL | 大消息 MiB | 峰值句柄 | 峰值私有 MiB | 末次私有 MiB |'
        '|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|'
        foreach ($r in $results) {
            "| $($r.Hash.Substring(0,12)) | $($r.Selftests) | $($r.Connections) | $($r.StatusCalls) | $($r.Modern) | $($r.Bridge) | $($r.PayloadMiB) | $($r.Handles) | $($r.PeakMiB) | $($r.LastMiB) |"
        }
        ''
        '每组使用独立的程序副本、通道和状态目录。程序文件哈希、CSV 样本及汇总数字已核对。各组运行时间有重叠。统计只代表表中各自的程序版本。'
        ''
        if ($Archive) { "便携包内程序 SHA-256 为 $archiveHash。已核对 ZIP 校验文件和包内 EXE。" }
        if ($Asan) { "指定的调试版 ASan 程序 SHA-256 为 $asanHash。" }
        ''
        if ($ClientWatchCsv) {
            '## Codex CLI 长连接'
            ''
            "从 $from 到 $to，同一 Codex app-server 进程、同一临时对话成功查询 $n 次状态。发现的工具仅含授权的 3 项。主机锁屏时的查询样本为 $locked 次。"
            ''
            "测试期间主动停止并重启专用守护进程 $restarts 次。每次先确认客户端读到离线状态，再核对恢复后的身份和状态。在线状态查询的本机往返 P50 为 $p50 ms，P95 为 $p95 ms。不含初始化、停机和重启等待。未向模型发送对话。"
            ''
        }
        '## 如何解读'
        ''
        '- 状态采样只监测独立守护进程。压力轮次另含自检、进程间通信、提前断开、合成图像、租约互斥和释放。管道连接含主动断开的测试连接，不能作为成功业务请求数。'
        '- 扩展压力另测 MCP 2026-07-28、JSONL 和每轮两条 4 MiB 负载。MCP 状态调用只计算传统协议的状态查询。自检组次含跨轮重复。'
        '- 内存和句柄取自主守护进程各采样点。ASan 调试版保留释放后的内存用于诊断，应与 Release 分开观察。'
        '- 这些长测不启动席位，不锁定或解锁电脑。主机锁屏样本能确认守护进程在锁屏时回应。真实子桌面锁屏期间的画面、输入和作业需要独立验收。'
    )
    Set-Content -LiteralPath $Output -Value $lines -Encoding utf8
}
$results
