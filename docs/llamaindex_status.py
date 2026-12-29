"""Time ten read-only LlamaIndex queries against one running AstraDesk process."""
import argparse
import asyncio
import json
from contextlib import asynccontextmanager
from pathlib import Path
from statistics import median
from time import perf_counter

from llama_index.tools.mcp import BasicMCPClient, McpToolSpec
from mcp import ClientSession, StdioServerParameters
from mcp.client.stdio import stdio_client

STATUS = "astradesk_status"


@asynccontextmanager
async def connect(server: StdioServerParameters, reuse: bool):
    if not reuse:
        yield BasicMCPClient(command_or_url=server.command, args=server.args)
        return
    async with stdio_client(server) as streams:
        async with ClientSession(*streams) as session:
            await session.initialize()
            yield session


async def benchmark(server: StdioServerParameters) -> None:
    pid = None
    timings = {False: [], True: []}
    for run in range(7):
        # Warm up each mode once, then alternate which one goes first.
        for reuse in ((True, False) if run % 2 else (False, True)):
            start = perf_counter()
            async with connect(server, reuse) as client:
                spec = McpToolSpec(client=client, allowed_tools=[STATUS])
                tools = await spec.to_tool_list_async()
                if [t.metadata.name for t in tools] != [STATUS]:
                    raise RuntimeError("Expected one status tool")
                for _ in range(10 if run else 2):
                    reply = await tools[0].acall()
                    if reply.is_error or reply.raw_output.is_error:
                        raise RuntimeError("Status query failed")
                    status = json.loads(reply.raw_output.content[0].text)
                    current = status.get("daemonPid")
                    if not current:
                        raise RuntimeError("Open AstraDesk before measuring")
                    if pid is not None and current != pid:
                        raise RuntimeError("Desktop process changed during the test")
                    pid = current
            if run:
                timings[reuse].append((perf_counter() - start) * 1000)
    for reuse, times in timings.items():
        name = "Shared ClientSession" if reuse else "BasicMCPClient"
        print(f"{name} median for 10 queries: {median(times):.2f} ms")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("exe", type=Path)
    parser.add_argument("--channel")
    parser.add_argument("--state-dir", type=Path)
    options = parser.parse_args()
    if bool(options.channel) != bool(options.state_dir):
        parser.error("Specify both --channel and --state-dir for a custom profile")
    args = ["mcp", "--read-only", "--only", STATUS]
    if options.channel:
        args.extend(["--channel", options.channel, "--state-dir", str(options.state_dir.resolve(strict=True))])
    params = StdioServerParameters(command=str(options.exe.resolve(strict=True)), args=args)
    asyncio.run(asyncio.wait_for(benchmark(params), timeout=120))
