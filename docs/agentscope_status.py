"""Check a single Windows desktop from two AgentScope 2.0.13 clients."""
import argparse
import asyncio
import json
from contextlib import AsyncExitStack
from pathlib import Path

from agentscope.mcp import MCPClient, StdioMCPConfig

STATUS = "astradesk_status"


async def main(exe: Path, profile: list[str]) -> None:
    async with AsyncExitStack() as stack:
        names = ("observer", "review")
        calls = []
        for name in names:
            config = StdioMCPConfig(
                command=str(exe),
                args=["mcp", *profile, "--agent", name, "--read-only", "--only", STATUS],
            )
            client = MCPClient(
                name=name,
                is_stateful=True,
                mcp_config=config,
                enable_tools=[STATUS],
                execution_timeout=8,
            )
            await client.connect()
            stack.push_async_callback(client.close)
            tools = await client.list_tools()
            if [tool.name for tool in tools] != [f"mcp__{name}__{STATUS}"]:
                raise RuntimeError(f"Unexpected tools on {name}")
            calls.append(tools[0])

        replies = await asyncio.gather(*(call() for call in calls))
        statuses = [json.loads(reply.content[0].text) for reply in replies]
        for client_name, status in zip(names, statuses):
            print(client_name, status.get("state", "unknown"))
        pids = [status.get("daemonPid") for status in statuses]
        if all(pids):
            print("Same desktop process", pids[0] == pids[1])
        else:
            print("Desktop process unavailable")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("exe", type=Path, help="Path to AstraDesk.exe")
    parser.add_argument("--channel")
    parser.add_argument("--state-dir", type=Path)
    options = parser.parse_args()
    if bool(options.channel) != bool(options.state_dir):
        parser.error("Provide both --channel and --state-dir for a custom profile")
    profile_args = []
    if options.channel:
        directory = options.state_dir.resolve(strict=True)
        profile_args = ["--channel", options.channel, "--state-dir", str(directory)]
    asyncio.run(main(options.exe.resolve(strict=True), profile_args))
