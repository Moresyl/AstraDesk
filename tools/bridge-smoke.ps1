#requires -Version 7.2
# Offline, provider-shaped messages only. No API key, model, live user
# configuration, real input or child session is needed.
[CmdletBinding()]
param([string]$Exe = "$PSScriptRoot\..\build\bin\AstraDesk.exe")
. "$PSScriptRoot\qa-common.ps1"
. "$PSScriptRoot\mcp-common.ps1"

function Read-BridgeMessage($Client) {
    $read = $Client.StandardOutput.ReadLineAsync()
    Assert-Astra ($read.Wait(12000) -and $read.Result) 'Missing bridge reply'
    Assert-Astra ($read.Result -notmatch '"token"\s*:|fixture-secret') 'Private field in reply'
    return $read.Result | ConvertFrom-Json -Depth 48
}

function Invoke-BridgeTool([string]$Tool, [hashtable]$Params = @{}, [switch]$Reject) {
    $id = 'call_' + [guid]::NewGuid().ToString('N')
    $name = "astradesk_$Tool"
    $encoded = $Params | ConvertTo-Json -Depth 20 -Compress
    $request = switch ($format) {
        'responses' { @{type='function_call';name=$name;call_id=$id;arguments=$encoded} }
        'chat'      { @{type='function';id=$id;function=@{name=$name;arguments=$encoded}} }
        'ollama'    { @{type='function';function=@{index=0;name=$name;arguments=$Params}} }
        'claude'    { @{type='tool_use';id=$id;name=$name;input=$Params} }
        'gemini'    { @{functionCall=@{id=$id;name=$name;args=$Params}} }
        'jsonl'     { @{name=$name;id=$id;arguments=$Params} }
    }
    Send-TestMessage $client $request
    $out = Read-BridgeMessage $client
    Assert-Astra ($out.ok -eq !$Reject -and $out.reply) "$format $name unexpected outcome"
    $r = $out.reply
    switch ($format) {
        'responses' {
            Assert-Astra ($r.type -eq 'function_call_output' -and $r.call_id -eq $id) 'Responses correlation'
            return $r.output | ConvertFrom-Json -Depth 48
        }
        'chat' {
            Assert-Astra ($r.role -eq 'tool' -and $r.tool_call_id -eq $id) 'Chat correlation'
            return $r.content | ConvertFrom-Json -Depth 48
        }
        'ollama' {
            Assert-Astra ($r.role -eq 'tool' -and $r.tool_name -eq $name -and !$r.tool_call_id) 'Ollama tool name'
            return $r.content | ConvertFrom-Json -Depth 48
        }
        'claude' {
            Assert-Astra ($r.type -eq 'tool_result' -and $r.tool_use_id -eq $id -and $r.is_error -eq [bool]$Reject) 'Claude correlation'
            return $r.content[0].text | ConvertFrom-Json -Depth 48
        }
        'gemini' {
            $fn = $r.functionResponse
            Assert-Astra ($fn.id -eq $id -and $fn.name -eq $name) 'Gemini correlation'
            if ($Reject) { return $fn.response.error }
            return $fn.response.output
        }
        'jsonl' {
            Assert-Astra ($r.id -eq $id -and $r.name -eq $name) 'JSONL correlation'
            if ($Reject) { return $r.error }
            return $r.result
        }
    }
}

function Close-BridgeProcess($Client) {
    $Client.StandardInput.Close()
    Assert-Astra ($Client.WaitForExit(15000) -and $Client.ExitCode -eq 0) 'Bridge exit'
    Assert-Astra ($Client.StandardError.ReadToEnd() -notmatch 'ERROR: AddressSanitizer') 'ASan report'
    $Client.Dispose()
}

$instance = Start-AstraTestInstance $Exe
try {
    foreach ($format in 'responses','chat','ollama','claude','gemini','jsonl') {
        foreach ($write in $false,$true) {
            $arguments = @('bridge',$format)
            if ($write) { $arguments += '--allow-write' }
            $catalog = & $instance.Exe --channel $instance.Channel --state-dir $instance.StateDir @arguments --list | ConvertFrom-Json -Depth 48
            if ($format -eq 'gemini') { $catalog = $catalog.functionDeclarations }
            if ($format -in 'chat','ollama') { $catalog = $catalog.function }
            if ($format -eq 'ollama') {
                Assert-Astra (!$catalog[0].PSObject.Properties['strict']) 'Non-native Ollama tool field'
            }
            $expected = if ($write) { 50 } else { 15 }
            Assert-Astra ($catalog.Count -eq $expected -and ($catalog.name -contains 'astradesk_status') -and
                ($catalog.name -contains 'astradesk_lease') -eq $write) "$format catalog size or permissions"
            $schema = switch ($format) {
                'gemini' { 'parametersJsonSchema' }
                'claude' { 'input_schema' }
                'jsonl' { 'inputSchema' }
                default { 'parameters' }
            }
            $shot = ($catalog | Where-Object name -eq astradesk_screenshot).$schema.properties
            Assert-Astra (!$shot.path -and !$shot.inline -and $shot.format.enum -notcontains 'bmp') 'Unusable image schema'
            $guide = $catalog | Where-Object name -eq astradesk_guide
            Assert-Astra ($guide.$schema.properties.lang.enum -contains 'zh') "$format schema"
            if ($write) {
                $lease = $catalog | Where-Object name -eq astradesk_lease
                Assert-Astra (!$lease.$schema.properties.token -and !$lease.$schema.properties.agent -and
                    !$lease.$schema.properties.startSeat) "$format exposed local lease options"
                $arguments += @('--only','astradesk_status,astradesk_lease,astradesk_language,astradesk_guide')
            }

            $client = Open-TestClient $instance -Command $arguments
            try {
                $client.StandardInput.WriteLine('{"id":"broken"')
                Assert-Astra ((Read-BridgeMessage $client).errorCode -eq 'invalid_call') 'Malformed message accepted'
                if ($format -eq 'ollama') {
                    Send-TestMessage $client @{function=@{name='astradesk_status';arguments='{}'}}
                    Assert-Astra ((Read-BridgeMessage $client).errorCode -eq 'invalid_call') 'Accepted non-object arguments'
                    Send-TestMessage $client @{function=@{name='astradesk_status';arguments=@{}}}
                    Assert-Astra ((Read-BridgeMessage $client).reply.tool_name -eq 'astradesk_status') 'Missing optional type'
                }
                $s = Invoke-BridgeTool status
                Assert-Astra ($s.daemonPid -eq $instance.Process.Id -and !$s.lease.held) 'Wrong daemon or residual lease'
                $inject = Invoke-BridgeTool status @{token='fixture-secret'} -Reject
                Assert-Astra ($inject.errorCode -eq 'invalid_params') 'Allowed caller-supplied token'
                if (!$write) {
                    $bmp = Invoke-BridgeTool screenshot @{format='bmp'} -Reject
                    Assert-Astra ($bmp.errorCode -eq 'invalid_params') 'Unsupported image accepted'
                    Assert-Astra ((Invoke-BridgeTool guide @{lang='zh'}).text -match 'AstraDesk 操作指南') 'Chinese guide lost'
                    $deny = Invoke-BridgeTool language @{language='en'} -Reject
                    Assert-Astra ($deny.errorCode -eq 'tool_not_allowed') 'Read-only accepted write'
                    continue
                }
                $instructions = (Invoke-BridgeTool guide @{lang='en'}).text
                Assert-Astra ($instructions -match 'astradesk_lease' -and $instructions -notmatch 'startSeat') 'Bridge guide contains hidden lease options'
                $deny = Invoke-BridgeTool apps @{} -Reject
                Assert-Astra ($deny.errorCode -eq 'tool_not_allowed') 'Wrong bridge allowlist'
                $deny = Invoke-BridgeTool language @{language='en'} -Reject
                Assert-Astra ($deny.errorCode -eq 'lease_not_held') 'Write without lease'
                $deny = Invoke-BridgeTool lease @{action='acquire';startSeat=$false} -Reject
                Assert-Astra ($deny.errorCode -eq 'invalid_params') 'Unexpected lease option accepted'
                $grant = Invoke-BridgeTool lease @{action='acquire'}
                Assert-Astra ($grant.granted -and !$grant.token) 'Expected private grant'
                Assert-Astra ((Invoke-BridgeTool status).state -eq 'stopped') 'Lease started a seat'
                Assert-Astra ((Invoke-BridgeTool language @{language='en'}).language -eq 'en') 'Authorized write failed'
                $null = Invoke-BridgeTool lease @{action='renew';ttlSeconds=10}
            } finally {
                Close-BridgeProcess $client
                Wait-TestRelease $instance
            }
        }
    }
    Write-Output 'PASS offline Responses, Chat, Ollama, Claude, Gemini, JSONL, subset enforcement, error recovery, private token and EOF release'
} finally {
    Stop-AstraTestInstance $instance
}
