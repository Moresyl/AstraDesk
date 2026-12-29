"""Compare two AstraDesk observations inside a local AgentField skill."""
import argparse
import asyncio
from collections.abc import Callable
import json
import os
from pathlib import Path
import subprocess
import sys

IDENTITY = ("daemonPid", "sessionId", "hostPid")


def read_status(command: list[str]) -> dict:
    try:
        run = subprocess.run(command, capture_output=True, timeout=8, check=True)
        sample = json.loads(run.stdout)
        return sample if isinstance(sample, dict) else {}
    except (OSError, subprocess.SubprocessError, ValueError, RecursionError):
        # In particular, an offline daemon can return a nonzero exit and no JSON.
        return {}


def interactive(sample: dict) -> bool:
    return (
        sample.get("daemonRunning") is True
        and sample.get("state") == "ready"
        and sample.get("connected") is True
        and sample.get("desktopAvailable") is True
        and sample.get("seatDesktop") == "interactive"
        and all(type(sample.get(k)) is int and 0 < sample[k] < 0xFFFFFFFF for k in IDENTITY)
        and type(sample.get("disconnectCount")) is int
        and sample["disconnectCount"] >= 0
    )


def compare(before: dict, after: dict) -> dict:
    if not interactive(before) or not interactive(after):
        return {"decision": "wait", "reason": "unavailable"}
    if any(before[k] != after[k] for k in IDENTITY):
        return {"decision": "inspect", "reason": "identity_changed"}
    if before["disconnectCount"] != after["disconnectCount"]:
        return {"decision": "inspect", "reason": "disconnect_count_changed"}
    return {"decision": "stable", "reason": "matching_samples"}


def build_agent(sample: Callable[[], dict]):
    from agentfield import Agent

    # No listening server or workflow reporting endpoint for this local example.
    app = Agent(
        node_id="desktop-check", agentfield_server="", auto_register=False,
        callback_url="http://127.0.0.1", enable_did=False, vc_enabled=False,
    )

    @app.skill(tags=["windows"])
    async def check_desktop() -> dict:
        """Compare two observations without exposing the raw status to the workflow log."""
        before = await asyncio.to_thread(sample)
        if not interactive(before):
            return compare(before, {})
        await asyncio.sleep(1)
        return compare(before, await asyncio.to_thread(sample))

    return app


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("exe", type=Path, help="Path to an installed AstraDesk.exe")
    parser.add_argument("--channel")
    parser.add_argument("--state-dir", type=Path)
    args = parser.parse_args()
    if bool(args.channel) != bool(args.state_dir):
        parser.error("For a custom profile, supply both --channel and --state-dir")
    command = [str(args.exe.resolve(strict=True))]
    if args.channel:
        command += ["--channel", args.channel, "--state-dir", str(args.state_dir.resolve(strict=True))]
    command += ["--json", "status"]

    os.environ["LITELLM_LOCAL_MODEL_COST_MAP"] = "True"
    os.environ["LITELLM_TELEMETRY"] = "False"
    os.environ["AGENTFIELD_LOG_STDOUT"] = "false"
    app = build_agent(lambda: read_status(command))
    result = asyncio.run(app.call_local("check_desktop"))
    print(json.dumps(result))
    return 0 if result["decision"] == "stable" else 1


if __name__ == "__main__":
    sys.exit(main())
