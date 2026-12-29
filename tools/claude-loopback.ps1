# Helper for clients-smoke.ps1 -NativeClients -ClaudeTurn.
# Run an installed Claude Code client against a two-message fixture. Bind only
# to loopback. No account, external model, desktop interaction or credentials.
function Read-LocalClaudePost($Stream, [string]$Route) {
    $Stream.ReadTimeout = $Stream.WriteTimeout = 4000
    $crlf = [string][char]13 + [char]10
    $header = [Text.StringBuilder]::new()
    do {
        $byte = $Stream.ReadByte()
        Assert-Astra ($byte -ge 0 -and $header.Length -lt 16384) 'Invalid local request header'
        $null = $header.Append([char]$byte)
    } until ($byte -eq 10 -and $header.ToString().EndsWith($crlf + $crlf))
    $lines = $header.ToString().Split($crlf)
    $path = ($lines[0] -split ' ')[1].Split('?')[0]
    Assert-Astra ($lines[0].StartsWith('POST ') -and $path -ceq "$Route/v1/messages") 'Unexpected local fixture path'
    $size = @($lines | Where-Object { $_ -match '^Content-Length:\s*[0-9]+$' })
    Assert-Astra ($size.Count -eq 1) 'Missing content length'
    $length = [int]$size[0].Split(':')[1]
    Assert-Astra ($length -gt 0 -and $length -le 2MB) 'Unexpected local request size'
    $buffer = [byte[]]::new($length)
    for ($offset=0; $offset -lt $length;) {
        $count = $Stream.Read($buffer, $offset, $length-$offset)
        Assert-Astra ($count -gt 0) 'Truncated local request'
        $offset += $count
    }
    return [Text.Encoding]::UTF8.GetString($buffer) | ConvertFrom-Json -Depth 64
}

function Send-LocalClaudeStream($Stream, $Request, [int]$Step, [string]$Tool, [string]$Call, [string]$Answer) {
    $crlf = [string][char]13 + [char]10
    $lf = [string][char]10
    $message = @{id="msg_fixture_$Step";type='message';role='assistant';content=@();model=$Request.model
        stop_reason=$null;stop_sequence=$null;usage=@{input_tokens=100;output_tokens=1}}
    if ($Step -eq 1) {
        $block = @{type='tool_use';id=$Call;name=$Tool;input=@{}}
        $delta = @{type='input_json_delta';partial_json='{"probeCapture":true}'}
        $stop = 'tool_use'
    } else {
        $block = @{type='text';text=''}
        $delta = @{type='text_delta';text=$Answer}
        $stop = 'end_turn'
    }
    $events = @(
        @{type='message_start';message=$message}
        @{type='content_block_start';index=0;content_block=$block}
        @{type='content_block_delta';index=0;delta=$delta}
        @{type='content_block_stop';index=0}
        @{type='message_delta';delta=@{stop_reason=$stop;stop_sequence=$null};usage=@{output_tokens=12}}
        @{type='message_stop'}
    )
    $data = foreach ($item in $events) {
        "event: $($item.type)$($lf)data: $($item | ConvertTo-Json -Depth 10 -Compress)$lf$lf"
    }
    $body = [Text.Encoding]::UTF8.GetBytes($data -join '')
    $http = @('HTTP/1.1 200 OK','Content-Type: text/event-stream','Connection: close',
        "Content-Length: $($body.Length)",'','') -join $crlf
    $header = [Text.Encoding]::ASCII.GetBytes($http)
    $Stream.Write($header,0,$header.Length)
    $Stream.Write($body,0,$body.Length)
}

function Test-ClaudeTurn([string]$Command, [string]$ConfigPath, $Instance,
                         [scriptblock]$BeforeTool, [scriptblock]$CheckTool) {
    $server = [Net.Sockets.TcpListener]::new([Net.IPAddress]::Loopback,0)
    $client = $null
    $tool = 'mcp__astradesk__astradesk_status'
    $nonce = [guid]::NewGuid().ToString('N')
    $call = "toolu_$nonce"
    $answer = "STATUS_OK_$nonce"
    $route = "/$nonce"
    $opts = @('--bare','--restricted','--strict-mcp-config','--mcp-config',$ConfigPath,
        '--tools','','--allowedTools',$tool,'--permission-mode','dontAsk','--no-session-persistence',
        '--disable-slash-commands','--no-chrome','--prompt-suggestions','false',
        '--model','claude-sonnet-4-5','--system-prompt','Use only the requested status tool.',
        '--output-format','json','--print','Check the isolated AstraDesk test status.')
    $cfg = New-IsolatedClientConfig $Command $opts
    try {
        $server.Start(1)
        $cfg.Environment['ANTHROPIC_BASE_URL'] = "http://127.0.0.1:$($server.LocalEndpoint.Port)$route"
        $cfg.Environment['ANTHROPIC_API_KEY'] = 'offline-fixture-only'
        $cfg.Environment['ENABLE_TOOL_SEARCH'] = 'false'
        $client = [Diagnostics.Process]::Start($cfg)
        $stdout = $client.StandardOutput.ReadToEndAsync()
        $stderr = $client.StandardError.ReadToEndAsync()
        $client.StandardInput.Close()
        foreach ($step in 1,2) {
            $end = [DateTime]::UtcNow.AddSeconds(60)
            while (!$server.Pending()) {
                Assert-Astra (!$client.HasExited -and [DateTime]::UtcNow -lt $end) "Missing Claude fixture request $step"
                Start-Sleep -Milliseconds 40
            }
            $peer = $server.AcceptTcpClient()
            try {
                $stream = $peer.GetStream()
                $post = Read-LocalClaudePost $stream $route
                $catalog = @($post.tools | Where-Object name -like 'mcp__*')
                Assert-Astra ($post.stream -and $catalog.Count -eq 1 -and $catalog[0].name -ceq $tool -and
                    $catalog[0].input_schema.properties.probeCapture.type -eq 'boolean') 'Claude did not expose exactly the selected MCP schema'
                if ($step -eq 1 -and $BeforeTool) { & $BeforeTool }
                if ($step -eq 2) {
                    $result = @($post.messages[-1].content | Where-Object tool_use_id -ceq $call)
                    Assert-Astra ($post.messages[-1].role -eq 'user' -and $result.Count -eq 1 -and
                        $result[0].type -eq 'tool_result' -and !$result[0].is_error) 'Claude rejected the tool or returned the wrong call ID'
                    $content = $result[0].content
                    $json = if ($content -is [string]) { $content } else { $content[0].text }
                    $status = $json | ConvertFrom-Json -Depth 32
                    Assert-Astra ($status.daemonPid -eq $Instance.Process.Id -and $status.channel -eq $Instance.Channel -and
                        $status.stateDir -eq $Instance.StateDir -and $status.state -eq 'stopped' -and
                        !$status.seatReady -and !$status.captureProbe.ok -and
                        $status.captureProbe.errorCode -eq 'seat_not_ready') 'Claude returned stale status or lost probeCapture'
                    if ($CheckTool) { & $CheckTool $status }
                    else { Assert-Astra (!$status.lease.held) 'Unexpected lease in Claude status' }
                }
                Send-LocalClaudeStream $stream $post $step $tool $call $answer
            } finally { $peer.Dispose() }
        }
        Assert-Astra ($client.WaitForExit(12000) -and $client.ExitCode -eq 0 -and
            $stdout.Wait(3000) -and $stderr.Wait(3000)) 'Claude did not finish the offline turn'
        $final = $stdout.Result | ConvertFrom-Json -Depth 32
        Assert-Astra (!$final.is_error -and $final.result -ceq $answer -and !$final.permission_denials) 'Missing final fixture response'
        'PASS real Claude Code tool selection, status probe, MCP result correlation and final reply using local simulated responses'
    } finally {
        $server.Stop()
        if ($client) {
            if (!$client.HasExited -and !$client.WaitForExit(2500)) { $client.Kill($true); $null = $client.WaitForExit(3000) }
            $client.Dispose()
        }
    }
}
