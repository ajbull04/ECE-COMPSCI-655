"""Exercise the real WebSocket protocol without robot hardware."""
import argparse
import asyncio
import json
import os

from websockets.asyncio.client import connect


async def run(url, device_id):
    token = os.environ.get("DESK_DEVICE_TOKEN")
    if not token:
        raise SystemExit("Set DESK_DEVICE_TOKEN to the same value used by the backend.")
    async with connect(url, additional_headers={"Authorization": f"Bearer {token}"}) as ws:
        await ws.send(json.dumps({"type": "hello", "protocol": 1, "device_id": device_id}))
        hello = json.loads(await ws.recv())
        assert hello["type"] == "hello_ack", hello
        print(f"Registered {device_id}")
        for event, expected in [("ptt_pressed", "listening"), ("ptt_released", "idle")]:
            await ws.send(json.dumps({"type": "event", "name": event}))
            response = json.loads(await ws.recv())
            assert response["type"] == "command", response
            assert response["args"]["state"] == expected, response
            print(f"{event} -> set_face({expected})")
            await ws.send(json.dumps({"type": "ack", "command_id": response["command_id"], "status": "ok"}))
        await ws.send(json.dumps({"type": "event", "name": "heartbeat"}))
        assert json.loads(await ws.recv())["type"] == "heartbeat_ack"
        print("PASS: button events, face commands, acknowledgments, heartbeat")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--url", default="ws://127.0.0.1:8000/device")
    parser.add_argument("--device-id", default="stackchan-simulator")
    args = parser.parse_args()
    asyncio.run(run(args.url, args.device_id))
