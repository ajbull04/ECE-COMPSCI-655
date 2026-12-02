"""Test the Pi's actual MCP timers without making an OpenAI request."""
import argparse
import asyncio
import json
import os
from pathlib import Path
import sys
from uuid import uuid4

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from backend.timer_tools import TimerTools
from backend.timers import TimerStore


async def run(args):
    store = TimerStore(os.environ.get("DESK_TIMER_DB", str(ROOT / ".state/timers.sqlite3")))
    names = {"set": "set_timer", "list": "list_timers", "cancel": "cancel_timers"}
    arguments = {"duration_seconds": args.seconds} if args.command == "set" else {}
    async with TimerTools(store) as tools:
        result = await tools.call(names[args.command], arguments, str(uuid4()))
    print(json.dumps(result, indent=2))
    return 0 if result.get("ok") else 1


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="command", required=True)
    sub.add_parser("set").add_argument("seconds", type=int)
    sub.add_parser("list")
    sub.add_parser("cancel")
    raise SystemExit(asyncio.run(run(parser.parse_args())))
