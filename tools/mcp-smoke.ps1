# PowerShell 7. Runs a real stdio client against a fresh, idle daemon. Never starts a seat.
param([string]$Exe = "$PSScriptRoot\..\build\bin\AstraDesk.exe")
. "$PSScriptRoot\qa-common.ps1"

. "$PSScriptRoot\mcp-common.ps1"

function Assert-ProtocolError($Client, [string]$Method, [hashtable]$Params, [int]$Code) {
    $id = [guid]::NewGuid().ToString('N')
    Send-TestMessage $Client @{jsonrpc='2.0';id=$id;method=$Method;params=$Params}
    $read = $Client.StandardOutput.ReadLineAsync()
    Assert-Astra ($read.Wait(5000) -and $read.Result) "Timeout on $Method"
    $msg = $read.Result | ConvertFrom-Json -Depth 32
    Assert-Astra ($msg.id -eq $id -and $msg.error.code -eq $Code) "Wrong rejection for $Method"
}

function Test-OperatorHelp($Client, $Hello, [bool]$ReadOnly) {
    Assert-Astra ($Hello.capabilities.resources -and $Hello.capabilities.prompts) 'Guide capabilities missing'
    $resources = (Invoke-TestMethod $Client 'resources/list').resources
    Assert-Astra ($resources.Count -eq 2 -and $resources.uri -contains 'astradesk://guide/zh' -and $resources.uri -contains 'astradesk://guide/en') 'Guide catalog'
    foreach ($lang in 'zh','en') {
        $uri = "astradesk://guide/$lang"
        $resource = (Invoke-TestMethod $Client 'resources/read' @{uri=$uri}).contents[0]
        $guide = (Invoke-TestTool $Client guide @{lang=$lang}).structuredContent
        Assert-Astra ($resource.uri -eq $uri -and $resource.mimeType -eq 'text/markdown' -and $resource.text -eq $guide.text) 'Guide mismatch'
        Assert-Astra ($guide.readOnly -eq $ReadOnly -and $guide.lang -eq $lang -and $guide.text -match 'seatDesktop' -and ($guide.text -match 'astradesk_lease') -ne $ReadOnly) 'Guide access mismatch'
    }
    Assert-ProtocolError $Client 'resources/read' @{uri='file:///should-never-open'} -32002
    Assert-ProtocolError $Client 'prompts/get' @{name='inspect_seat';arguments=@{lang=1}} -32602
    $bad = Invoke-TestTool $Client guide @{lang='bad'}
    Assert-Astra ($bad.isError -and $bad.structuredContent.errorCode -eq 'invalid_params') 'Invalid guide language'
    $prompts = (Invoke-TestMethod $Client 'prompts/list').prompts
    $inspect = (Invoke-TestMethod $Client 'prompts/get' @{name='inspect_seat';arguments=@{lang='zh'}}).messages[0]
    Assert-Astra ($prompts.name -contains 'inspect_seat' -and $inspect.role -eq 'user' -and $inspect.content.text -match '只读检查 AstraDesk') 'Inspection prompt'
    if ($ReadOnly) {
        Assert-Astra ($prompts.Count -eq 1) 'Mutating prompt advertised'
        Assert-ProtocolError $Client 'prompts/get' @{name='test_app'} -32602
    } else {
        $test = (Invoke-TestMethod $Client 'prompts/get' @{name='test_app'}).messages[0]
        Assert-Astra ($prompts.name -contains 'test_app' -and $test.content.text -match 'expectedHwnd') 'Testing prompt'
    }
}

$instance = Start-AstraTestInstance $Exe
$client = $null
try {
    foreach ($abrupt in @($false, $true)) {
        $client = Open-TestClient $instance
        $hello = Invoke-TestMethod $client initialize @{protocolVersion='2025-06-18';capabilities=@{};clientInfo=@{name='中文测试';version='1'}}
        Assert-Astra ($hello.serverInfo.name -eq 'astradesk' -and $hello.protocolVersion -eq '2025-06-18') 'Handshake failed'
        Send-TestMessage $client @{jsonrpc='2.0';method='notifications/initialized'}
        Test-OperatorHelp $client $hello $false
        $tools = (Invoke-TestMethod $client 'tools/list').tools
        $names = $tools.name | Sort-Object -Unique
        Assert-Astra ($tools.Count -ge 41 -and $names -contains 'astradesk_mouse_down' -and $names -contains 'astradesk_mouse_up' -and $tools.Count -eq $names.Count -and $names -contains 'astradesk_lease') 'Wrong tool list'
        foreach ($tool in $tools) {
            Assert-Astra ($tool.inputSchema.type -eq 'object') "Bad schema for $($tool.name)"
        }
        $shot = ($tools | Where-Object name -eq 'astradesk_screenshot').inputSchema.properties
        Assert-Astra ($shot.waitMs.maximum -eq 10000 -and $shot.ifFrame.type -eq 'string') 'Missing frame wait schema'
        $actions = ($tools | Where-Object name -eq 'astradesk_input_sequence').inputSchema.properties.actions
        Assert-Astra ($actions.maxItems -eq 64 -and $actions.items.properties.type.enum.Count -eq 6) 'Missing input sequence schema'
        $batch = Invoke-TestTool $client input_sequence @{actions=@(@{type='pause';ms=1})}
        Assert-Astra ($batch.isError -and $batch.structuredContent.errorCode -eq 'seat_not_ready') 'Offline batch should require a seat'
        foreach ($badCall in @(
            @{name='input_sequence';fields=@{actions=@(@{type='pause';ms=2;extra=$true})}},
            @{name='kill_process';fields=@{pid=4294967296}},
            @{name='launch_agent';fields=@{tool='codex';argv=@("test" + [char]0 + "end")}},
            @{name='lease';fields=@{action='acquire';startSeat='false'}},
            @{name='display_set';fields=@{width=1600;persist=0}},
            @{name='focus';fields=@{}},
            @{name='window_action';fields=@{action='close';hwnd=1}},
            @{name='window_action';fields=@{action='raise';pid=1;hwnd=1;x=5}},
            @{name='window_action';fields=@{action='move';pid=1;hwnd=1;x=5;y=5;width=100}},
            @{name='exec_cancel';fields=@{}}
        )) {
            $badResult = Invoke-TestTool $client $badCall.name $badCall.fields
            Assert-Astra ($badResult.isError -and $badResult.structuredContent.errorCode -eq 'invalid_params') "Missing validation on $($badCall.name)"
        }
        $catalog = (Invoke-TestTool $client apps).structuredContent
        $ids = @($catalog.agents.id)
        $advertised = ($tools | Where-Object name -eq 'astradesk_launch_agent').inputSchema.properties.tool.enum
        Assert-Astra ($ids.Count -ge 12 -and $ids -contains 'claude' -and $ids -contains 'codex' -and !(Compare-Object $ids $advertised)) 'Agent schema and catalog differ'
        Assert-Astra (!($catalog.agents | Where-Object running) -and !$catalog.sessionId) 'Offline discovery leaked host processes'
        $offline = Invoke-TestTool $client launch_agent @{tool='claude';argv=@('--help')}
        Assert-Astra ($offline.isError -and $offline.structuredContent.errorCode -eq 'seat_not_ready') 'Offline launch should require a seat'
        if (!$abrupt) {
            $client.StandardInput.WriteLine('{' + (' ' * (8MB)) + '}')
            $oversized = $client.StandardOutput.ReadLineAsync()
            Assert-Astra ($oversized.Wait(12000) -and ($oversized.Result | ConvertFrom-Json).error.code -eq -32600) 'No request size limit'
            Send-TestMessage $client @{jsonrpc='2.0';method='tools/call';params=@{name='astradesk_lease';arguments=@{action='acquire';startSeat=$false}}}
            Send-TestMessage $client @{jsonrpc='2.0';method='tools/list';id='星"桌\42'}
            Send-TestMessage $client @{jsonrpc='2.0';method='ping';id=42}
            $catalog = $client.StandardOutput.ReadLineAsync()
            Assert-Astra ($catalog.Wait(12000) -and ($catalog.Result | ConvertFrom-Json).id -ceq '星"桌\42') 'String ID or frame boundary lost'
            $ping = $client.StandardOutput.ReadLineAsync()
            Assert-Astra ($ping.Wait(12000) -and ($ping.Result | ConvertFrom-Json).id -eq 42) 'Pipelined message lost'
            Assert-Astra (!(Get-AstraResult $instance @{op='lease.status'}).held) 'Unacknowledged notification mutated the seat'
        }
        $health = (Invoke-TestTool $client status @{probeCapture=$true}).structuredContent
        Assert-Astra (!$health.captureProbe.ok -and $health.captureProbe.errorCode -eq 'seat_not_ready') 'Probe started a seat'
        Assert-Astra ($health.desktopAvailable -is [bool] -and !$health.desktopAvailable -and
            !$health.connected -and $health.disconnectCount -eq 0 -and $health.disconnectedMs -eq 0) 'MCP connection status'
        $state = Invoke-TestTool $client status
        Assert-Astra ($state.structuredContent.daemonPid -eq $instance.Process.Id -and $state.content[0].type -eq 'text') 'Wrong status'
        $agent = 'qa-测试'
        $argsAcquire = @{action='acquire';agent=$agent;startSeat=$false;ttlSeconds=20}
        $grant = (Invoke-TestTool $client lease $argsAcquire).structuredContent
        Assert-Astra ($grant.granted -and $grant.clientPid -eq $client.Id -and $grant.token -and $grant.agent -eq $agent) 'Lease was not bound to the MCP process'
        $check = Get-AstraResult $instance @{op='lease';agent=$agent;action='acquire';startSeat=$false}
        Assert-Astra (!$check.granted -and !$check.token -and $check.holder -eq $agent) 'Same-name client bypassed lease'
        foreach ($op in @('seat.language','display.set','exec.read','launch.agent','desktop.act','desktop.window','desktop.focus','input.sequence','input.down','input.up','input.release')) {
            $denied = Invoke-AstraRpc $instance @{op=$op;agent=$agent}
            Assert-Astra ($denied.errorCode -eq 'lease_required') "$op can bypass lease"
        }
        foreach ($req in @(@{op='screenshot'}, @{op='screenshot';inline=$true;path='blocked.png'})) {
            $denied = Invoke-AstraRpc $instance $req
            Assert-Astra ($denied.errorCode -eq 'lease_required') 'Saved screenshot bypassed the writer lease'
        }
        $observer = Open-TestClient $instance -ReadOnly
        try {
            $handshake = Invoke-TestMethod $observer initialize @{protocolVersion='2025-11-25';capabilities=@{};clientInfo=@{name='observer';version='1'}}
            Assert-Astra ($handshake.protocolVersion -eq '2025-11-25' -and $handshake.instructions -match 'Read-only') 'Read-only handshake'
            Send-TestMessage $observer @{jsonrpc='2.0';method='notifications/initialized'}
            Test-OperatorHelp $observer $handshake $true
            $readTools = (Invoke-TestMethod $observer 'tools/list').tools
            $expected = @('guide','status','doctor','display_get','windows','observe','elements','inspect','wait_element','wait_window','exec_list','processes','apps','screenshot','pixels') | ForEach-Object { "astradesk_$_" }
            Assert-Astra (!(Compare-Object $expected $readTools.name) -and !($readTools | Where-Object { !$_.annotations.readOnlyHint })) 'Wrong read-only catalog'
            $shot = $readTools | Where-Object name -eq astradesk_screenshot
            Assert-Astra (!$shot.inputSchema.properties.path -and !$shot.inputSchema.properties.inline) 'Read-only screenshot schema'
            $injected = Invoke-TestTool $observer status @{op='quit'}
            Assert-Astra ($injected.isError -and $injected.structuredContent.errorCode -eq 'invalid_params') 'Unexpected argument accepted'
            $watch = (Invoke-TestTool $observer status).structuredContent
            Assert-Astra ($watch.daemonPid -eq $instance.Process.Id -and $watch.lease.held -and !$watch.lease.token) 'Observer cannot read status or saw a token'
            $colors = Invoke-TestTool $observer pixels @{points=@(@{x=1;y=2;rgb='#ef0100'});waitMs=500}
            Assert-Astra ($colors.structuredContent.errorCode -eq 'seat_not_ready') 'Color query blocked by another lease'
            $invalid = Invoke-TestTool $observer pixels @{points=@(@{x=-1;y=2})}
            Assert-Astra ($invalid.structuredContent.errorCode -eq 'invalid_params') 'Invalid pixel coordinate forwarded'
            $view = Invoke-TestTool $observer inspect @{includeActions=$true;maxWidth=480;ifFrame='previous'}
            Assert-Astra ($view.structuredContent.errorCode -eq 'seat_not_ready') 'Inspection blocked by lease'
            foreach ($arg in @(@{inline=$false},@{path='invalid.png'},@{maxWidth=10},@{region=@{x=1}})) {
                $rejected = Invoke-TestTool $observer inspect $arg
                Assert-Astra ($rejected.structuredContent.errorCode -eq 'invalid_params') 'Unsafe inspection options'
            }
            $shot = Invoke-TestTool $observer screenshot @{inline=$true}
            Assert-Astra ($shot.structuredContent.errorCode -eq 'seat_not_ready') 'Inline observation blocked by lease'
            foreach ($attempt in @(
                @{name='screenshot';fields=@{path='blocked.png';inline=$true}},
                @{name='screenshot';fields=@{inline=$false}},
                @{name='screenshot';fields=@{inline='false'}},
                @{name='lease';fields=@{action='acquire';startSeat=$false}},
                @{name='exec_read';fields=@{id='test'}},
                @{name='language';fields=@{language='en'}},
                @{name='window_action';fields=@{action='focus';pid=1;hwnd=1}},
                @{name='element_action';fields=@{name='test';action='focus';pid=1;hwnd=1}},
                @{name='input_sequence';fields=@{actions=@(@{type='pause';ms=1})}})) {
                $blocked = Invoke-TestTool $observer $attempt.name $attempt.fields
                Assert-Astra ($blocked.isError -and $blocked.structuredContent.errorCode -eq 'read_only') "Read-only bypass on $($attempt.name)"
            }
        } finally {
            $observer.StandardInput.Close()
            Assert-Astra ($observer.WaitForExit(8000) -and !$observer.ExitCode -and
                $observer.StandardError.ReadToEnd() -notmatch 'ERROR: AddressSanitizer') 'Observer failed to exit'
            $observer.Dispose()
        }
        foreach ($fields in @(@{action='set_value';value=''},@{action='set_range';number=2.5},
                             @{action='scroll';direction='down';amount='large'},@{action='scroll_into_view'})) {
            $resp = Invoke-TestTool $client element_action (@{name='test';pid=1;hwnd=1} + $fields)
            Assert-Astra ($resp.structuredContent.errorCode -eq 'seat_not_ready') 'Control action did not reach seat guard'
        }
        foreach ($fields in @(@{action='set_value'},@{action='toggle';value='abc'},@{action='scroll'},
                             @{action='set_range';number='5'},@{action='scroll_into_view';amount='small'})) {
            $resp = Invoke-TestTool $client element_action (@{name='test';pid=1;hwnd=1} + $fields)
            Assert-Astra ($resp.structuredContent.errorCode -eq 'invalid_params') 'Invalid control action accepted'
        }
        foreach ($fields in @(@{action='close'},@{action='move';x=-20;y=30;width=720;height=480})) {
            $resp = Invoke-TestTool $client window_action (@{pid=1;hwnd=1} + $fields)
            Assert-Astra ($resp.structuredContent.errorCode -eq 'seat_not_ready') 'Window action did not reach seat guard'
        }
        $wrong = Invoke-TestTool $client lease @{action='renew';token='wrong'}
        Assert-Astra ($wrong.isError -and $wrong.structuredContent.errorCode -eq 'lease_mismatch') 'Missing structured lease error'
        $renew = Invoke-TestTool $client lease @{action='renew';ttlSeconds=12}
        Assert-Astra ($renew.structuredContent.ttlSeconds -eq 12) 'MCP did not cache token'
        $release = Invoke-TestTool $client lease @{action='release'}
        Assert-Astra ($release.structuredContent.released) 'MCP release failed'
        Wait-TestRelease $instance
        $stale = Invoke-TestTool $client language @{language='zh';token=$grant.token;agent=$grant.agent}
        Assert-Astra ($stale.isError -and $stale.structuredContent.errorCode -eq 'lease_not_held') 'Stale writer token accepted'
        $again = (Invoke-TestTool $client lease $argsAcquire).structuredContent
        Assert-Astra ($again.granted -and $again.token -ne $grant.token) 'New lease reused the old token'
        if ($abrupt) { $client.Kill() } else { $client.StandardInput.Close() }
        Assert-Astra ($client.WaitForExit(8000)) 'MCP client failed to exit'
        Assert-Astra ($abrupt -or $client.ExitCode -eq 0) 'MCP error on EOF'
        Assert-Astra ($client.StandardError.ReadToEnd() -notmatch 'ERROR: AddressSanitizer') 'MCP sanitizer report'
        Wait-TestRelease $instance
        $leak = Get-ChildItem $instance.StateDir -File | Select-String -SimpleMatch -Pattern @($grant.token,$again.token) -List
        Assert-Astra (!$leak) 'Lease token leaked to disk'
        $client.Dispose()
        $client = $null
    }
    "PASS MCP stdio, $($tools.Count) tools, $($readTools.Count) read-only, guides, prompts, lease isolation, renewal, release, EOF and process loss"
} finally {
    if ($client) {
        if (!$client.HasExited) { $client.StandardInput.Close(); if (!$client.WaitForExit(3000)) { $client.Kill() } }
        $client.Dispose()
    }
    Stop-AstraTestInstance $instance
}
