#:package ModelContextProtocol.Core@2.5.0

// Optional Windows integration test. Run through mcp-lifetime.ps1 in an empty QA profile.
using Microsoft.Extensions.Logging;
using ModelContextProtocol.Client;
using ModelContextProtocol.Protocol;
using System.Diagnostics;
using System.Text.Json;
using System.Text.RegularExpressions;

const string Tool = "astradesk_status";
if (!OperatingSystem.IsWindows() || args.Length != 5 || !File.Exists(args[0]) ||
    !Regex.IsMatch(args[1], "^qa[0-9a-f]{14}$") || !Directory.Exists(args[2]) ||
    Path.GetFileName(args[2]) != $"state {args[1]}" ||
    !int.TryParse(args[3], out int owner) || owner <= 0 ||
    !int.TryParse(args[4], out int rounds) || rounds is < 1 or > 100)
{
    Console.Error.WriteLine("Use tools/mcp-lifetime.ps1 to create a disposable profile.");
    return 2;
}

Task<McpClient> Open(string agent, ProcessLog log, CancellationToken ct) =>
    McpClient.CreateAsync(new StdioClientTransport(new StdioClientTransportOptions
    {
        Command = args[0],
        Arguments = ["mcp", "--channel", args[1], "--state-dir", args[2],
                     "--agent", agent, "--read-only", "--only", Tool],
        ShutdownTimeout = TimeSpan.FromSeconds(3)
    }, log), cancellationToken: ct);

async Task CheckOwner(McpClient client, CancellationToken ct)
{
    var tools = await client.ListToolsAsync(cancellationToken: ct);
    if (tools.Count != 1 || tools[0].Name != Tool)
        throw new InvalidOperationException("Expected a status-only server.");
    var reply = await client.CallToolAsync(Tool, cancellationToken: ct);
    if (reply.IsError == true || reply.Content.Single() is not TextContentBlock text)
        throw new InvalidOperationException("MCP status unavailable.");
    using var json = JsonDocument.Parse(text.Text);
    var status = json.RootElement;
    if (status.GetProperty("daemonPid").GetInt32() != owner ||
        status.GetProperty("state").GetString() != "stopped" || status.GetProperty("sessionId").GetInt32() != 0)
        throw new InvalidOperationException("Unexpected desktop owner or session.");
}

for (int i = 0; i < rounds; ++i)
{
    using var timeout = new CancellationTokenSource(TimeSpan.FromSeconds(20));
    var ct = timeout.Token;
    using var retained = new ProcessLog();
    using var temporary = new ProcessLog();
    // Alternate the launch order. Always close the temporary client first.
    McpClient? first = i % 2 == 0 ? null : await Open("temporary", temporary, ct);
    try
    {
        await using var a = await Open("retained", retained, ct);
        await using (var b = first ?? await Open("temporary", temporary, ct))
        {
            first = null;
            if (temporary.Child.Id == retained.Child.Id || owner == temporary.Child.Id || owner == retained.Child.Id)
                throw new InvalidOperationException("Expected two transports and one independent owner.");
            await Task.WhenAll(CheckOwner(a, ct), CheckOwner(b, ct));
        }
        await temporary.AssertExited(ct);
        if (retained.Child.HasExited) throw new InvalidOperationException("Remaining transport closed.");
        await CheckOwner(a, ct);
    }
    finally
    {
        if (first is not null) await first.DisposeAsync();
    }
    await retained.AssertExited(ct);
}
return 0;

// In SDK 2.5.0 the transport logs a structured ProcessId when it starts its child.
// Keep a handle while the child is alive so Windows can report its exit code later.
sealed class ProcessLog : ILoggerFactory, ILogger
{
    private Process? child;
    public Process Child => child ?? throw new InvalidOperationException("Missing stdio process ID.");
    public ILogger CreateLogger(string categoryName) => this;
    public void AddProvider(ILoggerProvider provider) => throw new NotSupportedException();
    public IDisposable? BeginScope<TState>(TState state) where TState : notnull => null;
    public bool IsEnabled(LogLevel level) => level >= LogLevel.Information;

    public void Log<TState>(LogLevel level, EventId id, TState state, Exception? error,
                            Func<TState, Exception?, string> format)
    {
        if (state is not IEnumerable<KeyValuePair<string, object?>> fields) return;
        foreach (var field in fields)
        {
            if (field.Key != "ProcessId" || field.Value is not int pid || child is not null) continue;
            child = Process.GetProcessById(pid);
            _ = child.SafeHandle;
        }
    }

    public async Task AssertExited(CancellationToken ct)
    {
        await Child.WaitForExitAsync(ct);
        if (Child.ExitCode != 0) throw new InvalidOperationException($"Transport exit code {Child.ExitCode}.");
    }

    public void Dispose() => child?.Dispose();
}
