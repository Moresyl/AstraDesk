#requires -Version 7.2
# Validate generated configs. Optionally ask installed CLIs to load a throwaway
# profile. No API key, live user profile, model request or seat is required.
[CmdletBinding()]
param(
    [string]$Exe = "$PSScriptRoot\..\build\bin\AstraDesk.exe",
    [switch]$NativeClients,
    [switch]$ClaudeTurn,
    [switch]$LockReplay,
    [DateTimeOffset]$WatchUntil,
    [ValidateRange(1,3600)][int]$IntervalSeconds = 60,
    [ValidateRange(0,10000)][int]$RestartEvery = 30,
    [string]$WatchCsv
)
. "$PSScriptRoot\qa-common.ps1"
if ($LockReplay) {
    Assert-Astra ($NativeClients -and $ClaudeTurn -and !$WatchUntil) 'Lock replay requires -NativeClients -ClaudeTurn and no -WatchUntil'
    . "$PSScriptRoot\test-window.ps1"
    $replayClaude = (Get-Command claude.exe -CommandType Application -ErrorAction Stop | Select-Object -First 1).Source
}
if ($ClaudeTurn) {
    Assert-Astra $NativeClients '-ClaudeTurn requires -NativeClients'
    . "$PSScriptRoot\claude-loopback.ps1"
}
if ($WatchUntil) {
    Assert-Astra ($NativeClients -and $WatchUntil -gt [DateTimeOffset]::Now) 'A client watch requires -NativeClients and a future -WatchUntil'
    Assert-Astra ($WatchCsv -and !(Test-Path -LiteralPath $WatchCsv)) 'Choose a new -WatchCsv file'
    $WatchCsv = [IO.Path]::GetFullPath($WatchCsv)
    $null = [IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($WatchCsv))
}

$exePath = (Resolve-Path -LiteralPath $Exe).Path
$channel = 'qa' + [guid]::NewGuid().ToString('N').Substring(0,14)
$dir = [IO.Directory]::CreateDirectory("$PSScriptRoot\..\build\qa\clients $channel").FullName
$state = [IO.Directory]::CreateDirectory("$dir\中文 MCP").FullName
$probe = [guid]::NewGuid().ToString('N')

function Read-AstraConfig([string]$Name) {
    $text = Invoke-IsolatedClient $exePath @('--channel',$channel,'--state-dir',$state,'mcp-config',$Name)
    Assert-Astra ($text -and !$text.Contains($probe)) "Config failure or secret leak for $Name"
    return $text
}

function Send-CodexRequest($Client, $Id, [string]$Method, $Params) {
    $msg = @{id=$Id; method=$Method; params=$Params; jsonrpc='2.0'}
    $Client.StandardInput.WriteLine(($msg | ConvertTo-Json -Depth 15 -Compress))
    $end = [DateTime]::UtcNow.AddSeconds(25)
    do {
        $line = $Client.StandardOutput.ReadLineAsync()
        Assert-Astra ($line.Wait(25000) -and $line.Result) "Codex did not respond to $Method"
        $reply = $line.Result | ConvertFrom-Json -Depth 72
        if ($reply.method -match 'mcpServer/startup|mcp_startup' -and $reply.params.name -eq 'astradesk' -and $reply.params.status -eq 'failed') {
            throw "Codex could not start the test MCP server (request $Method)"
        }
        if ($reply.id -eq $Id -and !$reply.method) {
            Assert-Astra (!$reply.error) "Codex rejected $Method with code $($reply.error.code)"
            return $reply.result
        }
    } while ([DateTime]::UtcNow -lt $end)
    throw "Codex timed out waiting for $Method"
}

function Assert-ReplayStatus($Observed, $Instance, $Grant, [bool]$Locked) {
    Assert-Astra ($Observed.daemonRunning -and $Observed.daemonPid -eq $Instance.Process.Id -and
        $Observed.channel -ceq $Instance.Channel -and $Observed.stateDir -eq $Instance.StateDir -and
        $Observed.state -eq 'stopped' -and !$Observed.hostPid -and !$Observed.sessionId -and !$Observed.seatReady -and
        $Observed.hostLocked -is [bool] -and $Observed.hostLocked -eq $Locked -and $Observed.lockStateKnown -and
        $Observed.control -is [bool] -and !$Observed.control -and $Observed.captureProbe.ok -eq $false -and
        $Observed.captureProbe.errorCode -ceq 'seat_not_ready' -and !$Observed.captureProbe.data) 'Wrong lock state or unsafe parent fallback'
    Assert-Astra ($Observed.lease.held -and $Observed.lease.agent -ceq $Grant.agent -and
        $Observed.lease.acquiredAt -eq $Grant.acquiredAt -and !$Observed.lease.restoring -and
        !($Observed | ConvertTo-Json -Depth 32 -Compress).Contains($Grant.token)) 'Lost or exposed the QA lease'
}

# Keep the scoped Codex thread open during an actual Claude Code tool round trip.
# Only the empty, hidden QA window receives simulated WTS messages.
function Test-ClientLockReplay($CodexProcess, $ToolParams, $Instance, [string]$ClaudeExe) {
    $daemonProc = $Instance.Process
    $initial = Get-AstraResult $Instance @{op='status'}
    Assert-Astra (!$daemonProc.HasExited -and $Instance.Channel -cmatch '^qa[0-9a-f]{14}$' -and
        (Split-Path -Leaf $Instance.StateDir) -ceq "state $($Instance.Channel)" -and
        $initial.daemonPid -eq $daemonProc.Id -and $initial.channel -ceq $Instance.Channel -and
        $initial.stateDir -eq $Instance.StateDir -and $initial.state -eq 'stopped' -and !$initial.hostPid -and
        !$initial.sessionId -and !$initial.lease.held -and $initial.lockStateKnown) 'Refusing to replay on an unexpected desktop'
    $fixturePath = Join-Path $dir 'lock-read-only.json'
    Invoke-IsolatedClient $exePath ($prefix + @('claude','--only','astradesk_status')) |
        Set-Content -LiteralPath $fixturePath -Encoding utf8
    $lockArgs = $ToolParams.Clone()
    $lockArgs.arguments = @{probeCapture=$true}
    $grant = Get-AstraResult $Instance @{op='lease';action='acquire';agent='lock-test';startSeat=$false;ttlSeconds=120}
    Assert-Astra ($grant.granted -and $grant.token -and $grant.agent -ceq 'lock-test' -and $grant.acquiredAt) 'QA lease was not granted'
    try {
        $before = {
            [AstraTestWindow]::Notify($daemonProc.Id, $daemonProc.SessionId, 7)
            $lockedResult = Send-CodexRequest $CodexProcess 20001 'mcpServer/tool/call' $lockArgs
            Assert-Astra (!$lockedResult.isError) 'Codex status failed during simulated lock'
            Assert-ReplayStatus $lockedResult.structuredContent $Instance $grant $true
        }
        $check = {
            param($Observed)
            Assert-ReplayStatus $Observed $Instance $grant $true
            $renew = Get-AstraResult $Instance @{op='lease';action='renew';agent=$grant.agent;token=$grant.token;ttlSeconds=120}
            Assert-Astra ($renew.token -ceq $grant.token -and $renew.acquiredAt -eq $grant.acquiredAt) 'Lease renewal changed owner'
            [AstraTestWindow]::Notify($daemonProc.Id, $daemonProc.SessionId, 8)
            $unlockedResult = Send-CodexRequest $CodexProcess 20002 'mcpServer/tool/call' $lockArgs
            Assert-Astra (!$unlockedResult.isError) 'Codex status failed after simulated unlock'
            Assert-ReplayStatus $unlockedResult.structuredContent $Instance $grant $false
        }
        Test-ClaudeTurn $ClaudeExe $fixturePath $Instance -BeforeTool $before -CheckTool $check | Out-Host
    } finally {
        try {
            if (!$daemonProc.HasExited) {
                $restore = if ($initial.hostLocked) { 7 } else { 8 }
                [AstraTestWindow]::Notify($daemonProc.Id, $daemonProc.SessionId, $restore)
            }
        } finally {
            $done = Get-AstraResult $Instance @{op='lease';action='release';agent=$grant.agent;token=$grant.token}
            Assert-Astra $done.released 'QA lease not released'
        }
    }
    Write-Host 'PASS Codex and Claude Code on one daemon during simulated lock, lease renewal, no parent capture and Codex recovery'
}

function Test-CodexConnection($Client, [string[]]$Expected) {
    $Client.StandardInput.AutoFlush = $true
    $null = Send-CodexRequest $Client 1 initialize @{
        clientInfo=@{name='astradesk_test'; title='AstraDesk Test'; version='1.0.0'}
        capabilities=@{experimentalApi=$true}
    }
    $Client.StandardInput.WriteLine('{"jsonrpc":"2.0","method":"initialized"}')
    # A local ephemeral thread is required by MCP tool calls. Never send a turn.
    $thread = Send-CodexRequest $Client 2 'thread/start' @{
        cwd=$dir; ephemeral=$true; approvalPolicy='never'; sandbox='read-only'
    }
    Assert-Astra (!!$thread.thread.id) 'Missing Codex test thread'
    # An ephemeral thread can start before its stdio providers finish discovery.
    $until = [DateTime]::UtcNow.AddSeconds(12)
    $serial = 3
    do {
        $inventory = Send-CodexRequest $Client ($serial++) 'mcpServerStatus/list' @{
            threadId=$thread.thread.id; serverName='astradesk'; detail='toolsAndAuthOnly'
        }
        $server = $inventory.data | Where-Object name -EQ astradesk
        $found = @($server.tools.PSObject.Properties.Name)
        if ($found -contains 'astradesk_status') { break }
        Start-Sleep -Milliseconds 300
    } while ([DateTime]::UtcNow -lt $until)
    if ($Expected) {
        Assert-Astra ($found.Count -eq $Expected.Count -and !(Compare-Object $Expected $found)) 'Codex scoped catalog mismatch'
    } else {
        Assert-Astra ($found -contains 'astradesk_status' -and $found -contains 'astradesk_screenshot' -and
            $found -contains 'astradesk_launch_agent' -and $found -contains 'astradesk_pixels') "Missing Codex tools after $($serial - 3) probes"
    }
    $params = @{threadId=$thread.thread.id; server='astradesk'; tool='astradesk_status'; arguments=@{}}
    # Only the second, explicitly scoped app-server run is held open.
    $watch = $Expected -and $WatchUntil
    $iteration = 0
    if ($watch) { $sha = (Get-FileHash -LiteralPath $exePath).Hash }
    do {
        $iteration++
        $restart = $watch -and $RestartEvery -and ($iteration % $RestartEvery -eq 0)
        if ($restart) {
            # Reuse the same channel, Codex process and thread. The read-only
            # provider must observe the outage and then accept only our new PID.
            Stop-AstraTestInstance $instance
            $offline = Send-CodexRequest $Client ($serial++) 'mcpServer/tool/call' $params
            $gone = $offline.structuredContent
            Assert-Astra (!$offline.isError -and $gone.state -eq 'offline' -and !$gone.daemonRunning -and
                $gone.channel -eq $channel -and !$gone.seatReady) 'Codex returned stale status during outage'
            $replacement = Start-AstraTestDaemon $exePath $channel $state
            $old = $instance.Process
            $instance.Process = $replacement.Process
            $old.Dispose()
        }
        $timer = [Diagnostics.Stopwatch]::StartNew()
        $status = Send-CodexRequest $Client ($serial++) 'mcpServer/tool/call' $params
        $ms = $timer.Elapsed.TotalMilliseconds
        $s = $status.structuredContent
        Assert-Astra (!$status.isError -and $s.channel -eq $channel -and $s.stateDir -eq $state -and
            $s.daemonPid -eq $instance.Process.Id -and $s.daemonRunning -and $s.state -eq 'stopped' -and
            !$s.hostPid -and !$s.seatReady -and !$s.lease.held) 'Codex could not read test daemon status'
        if ($Expected) {
            # A missing field is also falsey. The inspection skill needs the
            # actual counters and identities to detect stale observations.
            foreach ($field in 'sessionId','hostPid','disconnectCount') {
                Assert-Astra ($s.$field -is [long] -and $s.$field -eq 0) "Missing or invalid stopped-state $field"
            }
        }
        if (!$watch) { break }
        [pscustomobject]@{
            time=[DateTimeOffset]::Now.ToString('o'); index=$iteration; codexPid=$Client.Id
            daemonPid=$instance.Process.Id; restarted=$restart; locked=$s.hostLocked; known=$s.lockStateKnown
            tools=$found.Count; latencyMs=[Math]::Round($ms,3); sha256=$sha
        } | Export-Csv -LiteralPath $WatchCsv -Append
        $remaining = ($WatchUntil - [DateTimeOffset]::Now).TotalMilliseconds
        if ($remaining -le 0) { break }
        Start-Sleep -Milliseconds ([int][Math]::Min($remaining, $IntervalSeconds * 1000.0))
    } while ([DateTimeOffset]::Now -lt $WatchUntil)
    if ($watch) {
        Assert-Astra ($sha -ceq (Get-FileHash -LiteralPath $exePath).Hash) 'Watched executable changed'
        Write-Host "PASS $iteration status samples on one Codex app-server, with planned daemon restarts every $RestartEvery samples"
    }
    if ($Expected -and $LockReplay) { Test-ClientLockReplay $Client $params $instance $replayClaude }
    return $found.Count
}

function New-IsolatedClientConfig([string]$Command, [string[]]$Arguments) {
    $cfg = [Diagnostics.ProcessStartInfo]::new($Command)
    $cfg.WorkingDirectory = $dir
    $cfg.UseShellExecute = $false
    $cfg.CreateNoWindow = $true
    $cfg.RedirectStandardOutput = $cfg.RedirectStandardInput = $cfg.RedirectStandardError = $true
    $cfg.StandardInputEncoding = $cfg.StandardOutputEncoding = $cfg.StandardErrorEncoding = [Text.UTF8Encoding]::new($false)
    $cfg.Environment.Clear()
    foreach ($key in 'PATH','SystemRoot','ComSpec','WINDIR','ProgramFiles','ProgramFiles(x86)','PATHEXT','OS','PROCESSOR_ARCHITECTURE','NUMBER_OF_PROCESSORS') {
        $v = [Environment]::GetEnvironmentVariable($key)
        if ($v) { $cfg.Environment[$key] = $v }
    }
    foreach ($key in 'USERPROFILE','HOME') { $cfg.Environment[$key] = $dir }
    foreach ($key in 'TEMP','TMP','LOCALAPPDATA','APPDATA','CODEX_HOME','CLAUDE_CONFIG_DIR','XDG_CONFIG_HOME','XDG_CACHE_HOME') {
        $cfg.Environment[$key] = [IO.Directory]::CreateDirectory("$dir\$key").FullName
    }
    foreach ($key in 'DISABLE_TELEMETRY','DISABLE_AUTOUPDATER','DISABLE_ERROR_REPORTING','CLAUDE_CODE_DISABLE_NONESSENTIAL_TRAFFIC','NO_COLOR') {
        $cfg.Environment[$key] = '1'
    }
    # The optional clients need only stdio and the local Claude fixture.
    $cfg.Environment['NO_PROXY'] = '127.0.0.1,localhost'
    $cfg.Environment['HTTPS_PROXY'] = $cfg.Environment['HTTP_PROXY'] = 'http://127.0.0.1:1'
    # Decode UTF-8 directly even in a hidden PowerShell with a legacy OEM
    # code page. Only the config generator receives the dummy test token.
    if ($Command -eq $exePath) { $cfg.Environment['ASTRADESK_TOKEN'] = $probe }
    foreach ($arg in $Arguments) { $cfg.ArgumentList.Add($arg) }
    return $cfg
}

function Invoke-IsolatedClient([string]$Command, [string[]]$Arguments, [switch]$AppServer, [string[]]$Expected) {
    $cfg = New-IsolatedClientConfig $Command $Arguments
    $client = [Diagnostics.Process]::Start($cfg)
    try {
        $err = $client.StandardError.ReadToEndAsync()
        if ($AppServer) { $count = Test-CodexConnection $client $Expected }
        $client.StandardInput.Close()
        $output = $client.StandardOutput.ReadToEndAsync()
        # Some Windows installations use a launcher and nested cmd.exe.
        # A cold native-client health check may exceed the local EXE budget.
        $budget = if ($Command -ne $exePath -and !$AppServer) { 90000 } else { 25000 }
        if (!$client.WaitForExit($budget)) {
            throw "$([IO.Path]::GetFileName($Command)) $($Arguments[0]) timed out after $budget ms"
        }
        # App-server helpers can inherit the log pipe after the server exits.
        # All required protocol replies have already been read and validated.
        if (!$AppServer) {
            Assert-Astra ($output.Wait(5000) -and $err.Wait(5000)) 'CLI left its stream open'
        }
        if ($client.ExitCode) { throw "Test CLI failed with code $($client.ExitCode) for $([IO.Path]::GetFileName($Command))" }
        if ($AppServer) { return $count }
        return $output.Result
    } finally {
        if (!$client.HasExited) {
            $client.StandardInput.Close()
            if (!$client.WaitForExit(6000)) {
                $client.Kill($true)
                $null = $client.WaitForExit(5000)
            }
        }
        $client.Dispose()
    }
}

$instance = $null
try {
    if ($NativeClients) {
        $instance = Start-AstraTestInstance $exePath $state
        $channel = $instance.Channel
        $state = $instance.StateDir
    }
    $other = Join-Path $dir 'do not create'
    $tail = @('--lang','en','--state-dir',$other,'--json','--debug','--channel','literal','--agent','test','两个 字','x&y','--')
    $options = @('--channel',$channel,'--state-dir',$state,'--json','launch','claude','--check','--arg','--json','--arg','--lang','--') + $tail
    $raw = Invoke-IsolatedClient $exePath $options
    Assert-Astra ($raw -and !$raw.Contains($probe) -and !(Test-Path -LiteralPath $other)) 'Argument check changed the profile or leaked a token'
    $preview = $raw | ConvertFrom-Json
    $expected = @('--json','--lang') + $tail
    Assert-Astra ($preview.ok -and $preview.result.tool -eq 'claude' -and
        (($preview.result.argv -join [char]1) -ceq ($expected -join [char]1))) 'Literal AI tool arguments changed'
    'PASS literal AI tool flags and local launch checks'
    $toml = Read-AstraConfig codex
    Assert-Astra ($toml.StartsWith('[mcp_servers.astradesk]') -and $toml.Contains($channel)) 'Invalid TOML section'
    $json = @{}
    foreach ($id in 'claude','gemini','cursor','windsurf','opencode','vscode','qwen','dsh','generic') {
        $json[$id] = Read-AstraConfig $id
        $config = $json[$id] | ConvertFrom-Json
        if ($id -eq 'opencode') {
            $spec = $config.mcp.astradesk
            Assert-Astra ($spec.type -ceq 'local' -and $spec.enabled) 'OpenCode transport'
            $command = $spec.command[0]
            $argv = @($spec.command | Select-Object -Skip 1)
        } elseif ($id -eq 'dsh') {
            $row = $config.insert[0]
            $spec = $row.config
            Assert-Astra (@($config).Count -eq 1 -and $config.insert.Count -eq 1 -and
                $row.id -ceq 'mcp-server-astradesk' -and $row.name -ceq '@deepseek-ai/dsh-mcp-manager/server' -and
                $spec.serverName -ceq 'astradesk' -and $spec.transport -ceq 'stdio') 'Invalid DSH server row'
            $command = $spec.command
            $argv = $spec.args
        } else {
            $spec = if ($id -eq 'vscode') { $config.servers.astradesk } else { $config.mcpServers.astradesk }
            $command = $spec.command
            $argv = $spec.args
        }
        Assert-Astra ($command -eq $exePath -and $argv.Count -eq 8 -and $argv[-1] -eq '--auto-daemon' -and $argv[0] -eq 'mcp' -and $argv[2] -eq $channel -and $argv[4] -eq $state -and $argv[6] -eq $id) "Invalid $id stdio command"
    }
    $prefix = @('--channel',$channel,'--state-dir',$state,'mcp-config')
    $readOnly = Invoke-IsolatedClient $exePath ($prefix + @('claude','--read-only')) | ConvertFrom-Json
    Assert-Astra ($readOnly.mcpServers.astradesk.args[-1] -eq '--read-only') 'Read-only mode lost in client configuration'
    # Exercise the exact tool scope published in the optional inspection skill.
    $only = 'astradesk_status,astradesk_windows,astradesk_elements'
    $skill = Get-Content -LiteralPath "$PSScriptRoot\..\skills\astradesk-inspect\SKILL.md"
    Assert-Astra ($skill -ccontains "mcp --read-only --only $only") 'Inspection skill and client scope differ'
    $mini = Invoke-IsolatedClient $exePath ($prefix + @('claude','--only',$only)) | ConvertFrom-Json
    $limited = $mini.mcpServers.astradesk.args
    Assert-Astra ($limited -contains '--only' -and $limited -contains $only -and $limited -contains '--read-only' -and
        $limited -notcontains '--auto-daemon') 'Scoped config was not restricted'
    $dsh = Invoke-IsolatedClient $exePath ($prefix + @('dsh','--only','astradesk_status','--read-only')) | ConvertFrom-Json
    $dshArgs = $dsh.insert[0].config.args
    Assert-Astra ($dshArgs[6] -ceq 'dsh' -and $dshArgs[7] -ceq '--only' -and $dshArgs[8] -ceq 'astradesk_status' -and
        $dshArgs[-1] -eq '--read-only' -and $dshArgs -notcontains '--auto-daemon') 'DSH status-only scope changed'
    'PASS 10 configuration templates, isolated channel, Unicode paths, credential exclusion and tool subsets'
    if (!$NativeClients) { return }

    $codex = Get-Command codex.exe -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($codex) {
        $null = [IO.Directory]::CreateDirectory("$dir\CODEX_HOME")
        Set-Content -LiteralPath "$dir\CODEX_HOME\config.toml" -Value $toml -Encoding utf8
        $version = (Invoke-IsolatedClient $codex.Source @('--version')).Trim()
        $config = Invoke-IsolatedClient $codex.Source @('mcp','get','astradesk','--json') | ConvertFrom-Json
        Assert-Astra ($config.name -eq 'astradesk' -and $config.enabled -and $config.transport.command -eq $exePath -and
            $config.transport.args[2] -eq $channel -and $config.transport.args[4] -eq $state) 'Codex parsed a different server command'
        $count = Invoke-IsolatedClient $codex.Source @('app-server','--listen','stdio://') -AppServer
        "PASS $version loaded config.toml, discovered $count tools and called astradesk_status"
        $limitedToml = Invoke-IsolatedClient $exePath ($prefix + @('codex','--only',$only))
        Assert-Astra ($limitedToml.Contains($only)) 'Invalid limited TOML'
        Set-Content -LiteralPath "$dir\CODEX_HOME\config.toml" -Value $limitedToml -Encoding utf8
        $count = Invoke-IsolatedClient $codex.Source @('app-server','--listen','stdio://') -AppServer -Expected ($only.Split(','))
        "PASS $version discovered exactly $count selected tools and called astradesk_status"
    } elseif ($WatchUntil -or $LockReplay) { throw 'A client watch or lock replay requires codex.exe' }
    else { 'SKIP codex.exe not installed' }

    $claude = Get-Command claude.exe -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($claude) {
        $null = [IO.Directory]::CreateDirectory("$dir\CLAUDE_CONFIG_DIR")
        Set-Content -LiteralPath "$dir\CLAUDE_CONFIG_DIR\.claude.json" -Value $json.claude -Encoding utf8
        $version = (Invoke-IsolatedClient $claude.Source @('--version')).Trim()
        $status = Invoke-IsolatedClient $claude.Source @('--bare','mcp','get','astradesk')
        Assert-Astra ($status.Contains($channel) -and $status.Contains($exePath)) 'Claude parsed a different server command'
        $log = Get-Content -LiteralPath "$state\astradesk.log" -ErrorAction SilentlyContinue | Select-String "mcp: serving on stdio .*$channel, agent claude"
        Assert-Astra ($log -and $status -match '(?i)\bconnected\b') 'Claude MCP health check did not connect'
        "PASS $version connected to AstraDesk over stdio"
        $inspect = Invoke-IsolatedClient $exePath ($prefix + @('claude','--read-only','--only',$only))
        Set-Content -LiteralPath "$dir\CLAUDE_CONFIG_DIR\.claude.json" -Value $inspect -Encoding utf8
        $status = Invoke-IsolatedClient $claude.Source @('--bare','mcp','get','astradesk')
        Assert-Astra ($status.Contains($channel) -and $status.Contains($exePath) -and $status.Contains($only) -and
            $status.Contains('--read-only') -and $status -match '(?i)\bconnected\b') 'Claude inspection profile did not connect'
        "PASS $version connected with the read-only inspection skill configuration"
        if ($ClaudeTurn) {
            $scoped = Invoke-IsolatedClient $exePath ($prefix + @('claude','--only','astradesk_status'))
            $fixture = Join-Path $dir 'read-only.json'
            Set-Content -LiteralPath $fixture -Value $scoped -Encoding utf8
            Test-ClaudeTurn $claude.Source $fixture $instance
        }
    } elseif ($ClaudeTurn) { throw 'The offline turn requires claude.exe' }
    else { 'SKIP claude.exe not installed' }
} finally {
    Stop-AstraTestInstance $instance
}
