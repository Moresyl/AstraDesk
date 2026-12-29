#requires -Version 7.2
# This harness talks only to child processes over redirected stdio. No desktop tool is called.
[CmdletBinding()]
param(
    [string]$Exe = "$PSScriptRoot\..\build\bin\AstraDesk.exe",
    [string]$Before,
    [string]$Output = "$PSScriptRoot\..\build\bench\results.json",
    [ValidateRange(3,200)][int]$Runs = 11,
    [ValidateRange(10,2000)][int]$Requests = 100
)
$ErrorActionPreference = 'Stop'
$root = [IO.Path]::GetFullPath((Split-Path -Parent ([IO.Path]::GetFullPath($Output))))
$null = New-Item -ItemType Directory -Force $root
$targets = [ordered]@{AstraDesk = (Resolve-Path -LiteralPath $Exe).Path}
if ($Before) { $targets.Before = (Resolve-Path -LiteralPath $Before).Path }
if (!('AstraMcpTrial' -as [type])) {
    Add-Type -TypeDefinition @'
using System;
using System.Diagnostics;
using System.IO;
using System.Text;
using System.Text.Json;
public static class AstraMcpTrial {
    private const string Init = @"{""jsonrpc"":""2.0"",""id"":1,""method"":""initialize"",""params"":{""protocolVersion"":""2025-06-18"",""capabilities"":{},""clientInfo"":{""name"":""bench"",""version"":""1.0""}}}";
    private const string Notify = @"{""jsonrpc"":""2.0"",""method"":""notifications/initialized""}";
    static string Ask(Process p, string input) {
        p.StandardInput.WriteLine(input);
        var read = p.StandardOutput.ReadLineAsync();
        if (!read.Wait(12000)) throw new TimeoutException("No stdio reply");
        return read.Result ?? throw new IOException("Unexpected EOF on stdout");
    }
    static JsonElement Result(string msg, int id) {
        using var doc = JsonDocument.Parse(msg);
        var root = doc.RootElement;
        if (root.GetProperty("jsonrpc").GetString() != "2.0" || root.GetProperty("id").GetInt32() != id ||
            !root.TryGetProperty("result", out var result)) throw new IOException("Unexpected MCP response");
        return result.Clone();
    }
    public class Trial {
        public double InitMs, PingUs, ListUs, PrivateMiB, WorkingMiB, CpuMs;
        public int ToolCount, ListBytes;
        public string Protocol, Version;
    }
    public static Trial Run(string exe, string dir, string channel, int count) {
        var cfg = new ProcessStartInfo(exe) {
            CreateNoWindow = true, UseShellExecute = false,
            RedirectStandardInput = true, RedirectStandardOutput = true, RedirectStandardError = true,
            StandardInputEncoding = new UTF8Encoding(false), StandardOutputEncoding = new UTF8Encoding(false),
            WorkingDirectory = dir
        };
        cfg.Environment.Remove("ASTRADESK_TOKEN");
        cfg.ArgumentList.Add("mcp");
        cfg.ArgumentList.Add("--channel"); cfg.ArgumentList.Add(channel);
        cfg.ArgumentList.Add("--state-dir"); cfg.ArgumentList.Add(Path.Combine(dir, channel));
        var sample = new Trial();
        var timer = Stopwatch.StartNew();
        using var p = Process.Start(cfg);
        try {
            p.StandardInput.AutoFlush = true;
            var line = Ask(p, Init);
            sample.InitMs = timer.Elapsed.TotalMilliseconds;
            var result = Result(line, 1);
            sample.Version = result.GetProperty("serverInfo").GetProperty("version").GetString();
            sample.Protocol = result.GetProperty("protocolVersion").GetString();
            p.StandardInput.WriteLine(Notify);
            int next = 2;
            foreach (string method in new[] { "ping", "tools/list" }) {
                string Request(int id) => "{\"jsonrpc\":\"2.0\",\"id\":" + id + ",\"method\":\"" + method + "\"}";
                for (int i = 0; i < 5; ++i) {
                    var warm = Result(Ask(p, Request(next)), next++);
                    if (method == "tools/list") sample.ToolCount = warm.GetProperty("tools").GetArrayLength();
                }
                if (method == "tools/list" && sample.ToolCount == 0) throw new IOException("Empty catalog");
                var requests = new string[count];
                var replies = new string[count];
                for (int i = 0; i < count; ++i) requests[i] = Request(next + i);
                timer.Restart();
                for (int i = 0; i < count; ++i) replies[i] = Ask(p, requests[i]);
                timer.Stop();
                double us = timer.Elapsed.TotalMicroseconds / count;
                if (method == "ping") sample.PingUs = us;
                else { sample.ListUs = us; sample.ListBytes = Encoding.UTF8.GetByteCount(replies[0]); }
                for (int i = 0; i < count; ++i) {
                    var item = Result(replies[i], next++);
                    if (method == "tools/list" && item.GetProperty("tools").GetArrayLength() != sample.ToolCount)
                        throw new IOException("Catalog changed");
                }
            }
            p.Refresh();
            sample.CpuMs = p.TotalProcessorTime.TotalMilliseconds;
            sample.PrivateMiB = p.PrivateMemorySize64 / 1048576.0;
            sample.WorkingMiB = p.WorkingSet64 / 1048576.0;
        } finally {
            if (!p.HasExited) p.StandardInput.Close();
            if (!p.WaitForExit(12000)) throw new TimeoutException("MCP did not exit on EOF");
        }
        if (p.ExitCode != 0) throw new IOException("MCP process failed");
        return sample;
    }
}
'@
}
$names = @($targets.Keys)
$channel = 'bench' + [guid]::NewGuid().ToString('N').Substring(0,10)
$trials = @()
# Rotate which program starts first. Discard one warm-up process per target.
for ($round = 0; $round -le $Runs; ++$round) {
    for ($n = 0; $n -lt $names.Count; ++$n) {
        $name = $names[($round + $n) % $names.Count]
        $sample = [AstraMcpTrial]::Run($targets[$name], $root, $channel, $Requests)
        if ($round) {
            $trials += $sample | Select-Object @{n='Name';e={$name}},@{n='Round';e={$round}},*
        }
    }
}
$summary = foreach ($name in $names) {
    $rows = @($trials | Where-Object Name -eq $name)
    $image = $targets[$name]
    $agg = [ordered]@{name=$name;version=$rows[0].Version;protocol=$rows[0].Protocol;tools=$rows[0].ToolCount;listBytes=$rows[0].ListBytes}
    foreach ($key in 'InitMs','PingUs','ListUs','PrivateMiB','WorkingMiB','CpuMs') {
        $vals = @($rows | ForEach-Object { $_.$key } | Sort-Object)
        foreach ($pct in 50,95) { $agg["$key$pct"] = [math]::Round($vals[[math]::Ceiling($pct * $vals.Count / 100) - 1],3) }
    }
    $agg.sha256 = (Get-FileHash -LiteralPath $image).Hash
    [pscustomobject]$agg
}
[ordered]@{time=(Get-Date -Format o);runs=$Runs;requestsPerMethod=$Requests;scope='local stdio only, no desktop or model';summary=@($summary);trials=$trials} |
    ConvertTo-Json -Depth 6 | Set-Content -LiteralPath $Output -Encoding utf8
$summary | Format-Table name,tools,listBytes,InitMs50,InitMs95,PingUs50,ListUs50,PrivateMiB50,WorkingMiB50
