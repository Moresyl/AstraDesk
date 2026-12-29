#requires -Version 7.2
# Use disposable, offline daemons. No real sessions, model turns or credentials.
param([string]$Exe = "$PSScriptRoot\..\build\bin\AstraDesk.exe")
. "$PSScriptRoot\qa-common.ps1"
. "$PSScriptRoot\mcp-common.ps1"

$meta = @{
    'io.modelcontextprotocol/protocolVersion' = '2026-07-28'
    'io.modelcontextprotocol/clientCapabilities' = @{}
    'io.modelcontextprotocol/clientInfo' = @{name='stateless-test'; version='1.0'}
}

function Invoke-Modern($Client, [string]$Method, [hashtable]$Params = @{}) {
    $fields = @{_meta=$meta} + $Params
    $reply = Invoke-TestMethod $Client $Method $fields
    Assert-Astra ($reply.resultType -eq 'complete' -and $reply._meta.'io.modelcontextprotocol/serverInfo'.name -eq 'astradesk') "Missing $Method result metadata"
    if ($Method -in 'server/discover','tools/list','resources/list','resources/templates/list','resources/read','prompts/list') {
        Assert-Astra ($reply.ttlMs -is [long] -and $reply.ttlMs -gt 0 -and $reply.cacheScope -ceq 'private') "Missing cache hints for $Method"
    } else {
        Assert-Astra ($null -eq $reply.ttlMs -and $null -eq $reply.cacheScope) "Unexpected cache hints on $Method"
    }
    return $reply
}

function Invoke-ModernTool($Client, [string]$Name, [hashtable]$Fields = @{}) {
    return Invoke-Modern $Client 'tools/call' @{name="astradesk_$Name";arguments=$Fields}
}

function Assert-Rejected($Client, [string]$Method, [hashtable]$Params, [int]$Code) {
    $id = [guid]::NewGuid().ToString('N')
    Send-TestMessage $Client @{jsonrpc='2.0';id=$id;method=$Method;params=$Params}
    $pending = $Client.StandardOutput.ReadLineAsync()
    Assert-Astra ($pending.Wait(8000) -and $pending.Result) "Timeout checking $Method"
    $reply = $pending.Result | ConvertFrom-Json -Depth 48
    Assert-Astra ($reply.id -eq $id -and $reply.error.code -eq $Code) "Expected $Code from $Method"
    if ($Code -eq -32022) {
        Assert-Astra ($reply.error.data.requested -eq '1900-01-01' -and $reply.error.data.supported -contains '2026-07-28') 'Missing version alternatives'
    }
}

$instance = Start-AstraTestInstance $Exe
$clients = @()
$grant = $null
try {
    $a = Open-TestClient $instance
    $clients += $a
    $b = Open-TestClient $instance
    $clients += $b
    $reader = Open-TestClient $instance -ReadOnly
    $clients += $reader
    Assert-Rejected $a 'server/discover' @{} -32602
    Assert-Rejected $a 'tools/list' @{_meta=@{'io.modelcontextprotocol/protocolVersion'='2026-07-28'}} -32602
    $unknown = $meta.Clone()
    $unknown['io.modelcontextprotocol/protocolVersion'] = '1900-01-01'
    Assert-Rejected $a 'server/discover' @{_meta=$unknown} -32022
    $discover = Invoke-Modern $a 'server/discover'
    Assert-Astra ($discover.supportedVersions -contains '2026-07-28' -and $discover.supportedVersions -contains '2025-11-25' -and
        $discover.capabilities.tools -and $discover.capabilities.resources -and $discover.capabilities.prompts) 'Discovery failed'
    Assert-Rejected $a 'tools/list' @{} -32602
    Assert-Rejected $a 'initialize' @{protocolVersion='2025-11-25'} -32602
    Assert-Rejected $a 'resources/read' @{_meta=$meta;uri='file:///test'} -32602
    Assert-Rejected $a 'tools/call' @{_meta=$meta;name='unknown'} -32602
    $list = (Invoke-Modern $a 'tools/list').tools
    Assert-Astra (($list | Where-Object name -eq 'astradesk_language').inputSchema.properties.token.type -eq 'string') 'Missing explicit lease parameters'
    foreach ($catalog in 'resources/list','resources/templates/list','prompts/list') {
        $null = Invoke-Modern $a $catalog
    }
    $help = (Invoke-Modern $a 'resources/read' @{uri='astradesk://guide/en'}).contents[0]
    $prompt = (Invoke-Modern $a 'prompts/get' @{name='test_app'}).messages[0]
    Assert-Astra ($help.text -match 'agent and token' -and $prompt.content.text -match 'agent and token') 'Misleading lease guidance'
    # A client can immediately call a tool without a discovery round trip.
    $status = (Invoke-ModernTool $b status).structuredContent
    Assert-Astra ($status.daemonPid -eq $instance.Process.Id -and !$status.lease.held) 'Direct call failed'
    $none = Invoke-ModernTool $a language @{language='en'}
    Assert-Astra ($none.structuredContent.errorCode -eq 'lease_not_held') 'Write succeeded without a lease'
    $name = 'A' + ('星' * 24)
    $grant = (Invoke-ModernTool $a lease @{action='acquire';agent=$name;ttlSeconds=30;startSeat=$false}).structuredContent
    Assert-Astra ($grant.granted -and $grant.token -and $grant.clientPid -eq 0 -and $grant.agent -eq ('A' + ('星' * 21))) 'Invalid durable lease or broken UTF-8'
    $identity = @{agent=$grant.agent;token=$grant.token}
    foreach ($c in $a,$b) {
        $missing = Invoke-ModernTool $c language @{agent=$grant.agent;language='en'}
        Assert-Astra ($missing.isError -and $missing.structuredContent.errorCode -eq 'lease_required') 'Implicit token leak'
        $bad = Invoke-ModernTool $c language @{agent=$grant.agent;token='wrong';language='en'}
        Assert-Astra ($bad.isError -and $bad.structuredContent.errorCode -eq 'lease_required') 'Wrong token accepted'
    }
    # Keep a task waiting behind the active lease. Check that ping bypasses
    # the tool queue and neither the queued nor the running call replies.
    $probe = [Diagnostics.Stopwatch]::StartNew()
    Send-TestMessage $b @{jsonrpc='2.0';id=310;method='tools/call';params=@{_meta=$meta;name='astradesk_lease'
        arguments=@{action='acquire';agent='waiting';waitMs=8000;startSeat=$false}}}
    Send-TestMessage $b @{jsonrpc='2.0';id='queued';method='tools/call';params=@{_meta=$meta;name='astradesk_status'}}
    Start-Sleep -Milliseconds 60
    $null = Invoke-Modern $b 'ping'
    Assert-Astra ($probe.ElapsedMilliseconds -lt 3000) 'Ping blocked by lease waiter'
    foreach ($request in 'queued',310) {
        Send-TestMessage $b @{jsonrpc='2.0';method='notifications/cancelled';params=@{_meta=$meta;requestId=$request}}
    }
    $afterCancel = Invoke-ModernTool $b status
    Assert-Astra ($probe.ElapsedMilliseconds -lt 3000 -and $afterCancel.structuredContent.lease.agent -eq $grant.agent) 'Cancellation was ignored or released a foreign lease'
    # A vanished reader must not leave an orphan waiting for the full lease
    # timeout. A batch caller can still read both replies after closing stdin.
    foreach ($order in 'output-first','input-first','read-to-end') {
        $waiter = Open-TestClient $instance
        $clients += $waiter
        $waitMs = if ($order -eq 'read-to-end') { 400 } else { 8000 }
        Send-TestMessage $waiter @{jsonrpc='2.0';id=1;method='tools/call';params=@{_meta=$meta;name='astradesk_lease'
            arguments=@{action='acquire';agent='offline-waiter';waitMs=$waitMs;startSeat=$false}}}
        Send-TestMessage $waiter @{jsonrpc='2.0';id=2;method='tools/call';params=@{_meta=$meta;name='astradesk_status'}}
        if ($order -eq 'output-first') { $waiter.StandardOutput.Close() }
        $waiter.StandardInput.Close()
        if ($order -eq 'input-first') {
            Start-Sleep -Milliseconds 200
            $waiter.StandardOutput.Close()
        }
        if ($order -eq 'read-to-end') {
            $lines = $waiter.StandardOutput.ReadToEndAsync()
            Assert-Astra ($lines.Wait(5000)) 'Batch did not finish after stdin EOF'
            $replies = @($lines.Result.Trim() -split "\r?\n" | ConvertFrom-Json -Depth 48)
            Assert-Astra ($replies.Count -eq 2 -and $replies[0].id -eq 1 -and
                $replies[0].result.structuredContent.granted -eq $false -and $replies[1].id -eq 2 -and
                $replies[1].result.structuredContent.daemonPid -eq $instance.Process.Id) 'Lost a queued reply at EOF'
        }
        Assert-Astra ($waiter.WaitForExit(3000) -and $waiter.ExitCode -eq 0) "Stuck MCP client ($order)"
        $stillHere = (Invoke-ModernTool $b status).structuredContent
        Assert-Astra ($stillHere.daemonPid -eq $instance.Process.Id -and $stillHere.lease.agent -eq $grant.agent -and
            !$stillHere.sessionId) 'Disconnect affected the other client'
    }
    # Re-acquiring with a valid token is a renewal. Losing its response
    # must leave the previously delivered lease usable by the owner.
    $renewing = Open-TestClient $instance
    $clients += $renewing
    $null = Invoke-Modern $renewing 'server/discover'
    $renewing.StandardOutput.Close()
    Send-TestMessage $renewing @{jsonrpc='2.0';id=1;method='tools/call';params=@{_meta=$meta;name='astradesk_lease'
        arguments=($identity + @{action='acquire';ttlSeconds=45;startSeat=$false})}}
    $deadline = [DateTime]::UtcNow.AddSeconds(4)
    do {
        Start-Sleep -Milliseconds 30
        $active = Get-AstraResult $instance @{op='lease.status'}
    } while ($active.ttlSeconds -ne 45 -and [DateTime]::UtcNow -lt $deadline)
    $renewing.StandardInput.Close()
    Assert-Astra ($active.ttlSeconds -eq 45 -and $renewing.WaitForExit(3000) -and !$renewing.ExitCode) 'Missing test renewal'
    $a.StandardInput.Close()
    Assert-Astra ($a.WaitForExit(5000) -and $a.ExitCode -eq 0) 'Initial client did not exit'
    $renew = Invoke-ModernTool $b lease ($identity + @{action='renew';ttlSeconds=20})
    Assert-Astra (!$renew.isError -and $renew.structuredContent.ttlSeconds -eq 20) 'Cross-process renewal failed'
    $write = Invoke-ModernTool $b language ($identity + @{language='en'})
    Assert-Astra (!$write.isError) 'Authorized write rejected'
    $again = Invoke-ModernTool $b language @{language='zh'}
    Assert-Astra ($again.isError -and $again.structuredContent.errorCode -eq 'lease_required') 'Second request inherited authority'
    $observation = (Invoke-Modern $reader 'tools/list').tools
    Assert-Astra (!($observation | Where-Object { !$_.annotations.readOnlyHint })) 'Read-only list exposed writes'
    Assert-Rejected $reader 'tools/call' @{_meta=$meta;name='astradesk_language';arguments=($identity + @{language='zh'})} -32602
    $released = Invoke-ModernTool $b lease ($identity + @{action='release'})
    Assert-Astra ($released.structuredContent.released) 'Cross-process release failed'
    Wait-TestRelease $instance
    $expired = Invoke-ModernTool $b language ($identity + @{language='zh'})
    Assert-Astra ($expired.isError -and $expired.structuredContent.errorCode -eq 'lease_not_held') 'Released token replayed'
    $leak = Get-ChildItem $instance.StateDir -File | Select-String -SimpleMatch -Pattern $grant.token -List
    Assert-Astra (!$leak) 'Stateless lease token leaked to disk'
    $grant = $null
    # Stateless grants outlive the stdio process. Lose the reply while stdin
    # is still open to exercise write failure independently of EOF handling.
    $lost = Open-TestClient $instance
    $clients += $lost
    $null = Invoke-Modern $lost 'server/discover'
    $lost.StandardOutput.Close()
    Send-TestMessage $lost @{jsonrpc='2.0';id=1;method='tools/call';params=@{_meta=$meta;name='astradesk_lease'
        arguments=@{action='acquire';agent='lost-reply';startSeat=$false;ttlSeconds=10}}}
    $log = Join-Path $instance.StateDir 'astradesk.log'
    $deadline = [DateTime]::UtcNow.AddSeconds(4)
    do {
        Start-Sleep -Milliseconds 30
        $granted = Select-String -LiteralPath $log -SimpleMatch 'lease: granted to lost-reply (' -Quiet
    } while (!$granted -and [DateTime]::UtcNow -lt $deadline)
    Assert-Astra $granted 'Missing lost-reply test grant'
    Wait-TestRelease $instance
    $lost.StandardInput.Close()
    Assert-Astra ($lost.WaitForExit(3000) -and !$lost.ExitCode) 'Failed to unwind undelivered grant'
    'PASS MCP disconnect order, queued batch replies and undelivered lease cleanup'
    $observe = 'astradesk_status,astradesk_elements,astradesk_pixels'
    $small = Open-TestClient $instance -Command @('mcp','--only',$observe)
    $clients += $small
    $sub = Invoke-Modern $small 'server/discover'
    Assert-Astra ($sub.instructions -match 'Read-only' -and !$sub.capabilities.resources -and !$sub.capabilities.prompts) 'Limited server capabilities'
    $exposed = (Invoke-Modern $small 'tools/list').tools
    Assert-Astra ($exposed.Count -eq 3 -and !(Compare-Object $exposed.name ($observe -split ','))) 'Wrong MCP subset'
    Assert-Rejected $small 'tools/call' @{_meta=$meta;name='astradesk_windows';arguments=@{}} -32602
    Assert-Rejected $small 'prompts/list' @{_meta=$meta} -32601
    Assert-Rejected $small 'resources/read' @{_meta=$meta;uri='astradesk://guide/en'} -32601
    Assert-Astra ((Invoke-ModernTool $small status).structuredContent.daemonPid -eq $instance.Process.Id) 'Selected status failed'

    $writer = Open-TestClient $instance -Command @('mcp','--only','astradesk_language,astradesk_lease')
    $clients += $writer
    $init = Invoke-TestMethod $writer initialize @{protocolVersion='2025-11-25'}
    Assert-Astra (!$init.capabilities.resources -and !$init.capabilities.prompts) 'Legacy restricted capabilities'
    $tools = (Invoke-TestMethod $writer 'tools/list').tools
    $lease = $tools | Where-Object name -eq 'astradesk_lease'
    Assert-Astra ($tools.Count -eq 2 -and $lease -and !$lease.inputSchema.properties.startSeat) 'Legacy subset mismatch'
    $denied = Invoke-TestTool $writer status
    Assert-Astra ($denied.structuredContent.errorCode -eq 'tool_not_allowed') 'Legacy allowed hidden status tool'
    $denied = Invoke-TestTool $writer language @{language='zh'}
    Assert-Astra ($denied.structuredContent.errorCode -eq 'lease_not_held') 'Legacy subset wrote without lease'
    $grant = (Invoke-TestTool $writer lease @{action='acquire'}).structuredContent
    Assert-Astra ($grant.granted -and (Get-AstraResult $instance @{op='status'}).state -eq 'stopped') 'Unexpected seat start'
    $write = Invoke-TestTool $writer language @{language='zh'}
    Assert-Astra (!$write.isError) 'Selected tool rejected after grant'
    $null = Invoke-TestTool $writer lease @{action='release'}
    Wait-TestRelease $instance
    $grant = $null
    foreach ($badCsv in 'astradesk_language','astradesk_lease,unknown','astradesk_status,','astradesk_status,astradesk_status') {
        $bad = Open-TestClient $instance -Command @('mcp','--only',$badCsv)
        $clients += $bad
        $bad.StandardInput.Close()
        Assert-Astra ($bad.WaitForExit(5000) -and $bad.ExitCode -eq 2) "Accepted invalid --only value"
    }
    'PASS closed subsets, implicit observation mode, restricted writer lease and hidden methods'
    'PASS MCP 2026-07-28 discovery, direct calls, required metadata, independent clients, cancellation, explicit lease, stale tokens and read-only restrictions'
} finally {
    if ($grant -and $grant.granted) {
        $null = Invoke-AstraRpc $instance @{op='lease';action='release';agent=$grant.agent;token=$grant.token}
    }
    foreach ($c in $clients) {
        if (!$c.HasExited) { $c.StandardInput.Close(); if (!$c.WaitForExit(3000)) { $c.Kill() } }
        $c.Dispose()
    }
    Stop-AstraTestInstance $instance
}
