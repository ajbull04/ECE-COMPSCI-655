import asyncio
import base64
import json

import pytest
from fastapi.testclient import TestClient

from backend.app import create_app
from backend.timer_tools import TimerTools
from backend.timers import TimerStore
from backend.voice import VoiceError, openai_reply
from tests.test_audio import HEADERS, TOKEN
from tests.test_voice import FakeSocket


@pytest.fixture
def timers(tmp_path):
    now = [1000.0]
    return TimerStore(tmp_path / "timers.sqlite3", clock=lambda: now[0]), now


def test_timer_expiration_delivery_ack_and_restart(timers):
    store, now = timers
    timer = store.set_timer(30, "call-1")
    assert store.next_alarm() == {"alarm_id": None}
    assert not store.acknowledge(timer["timer_id"])  # Cannot acknowledge before due.
    now[0] += 31
    restarted = TimerStore(store.path, clock=lambda: now[0])
    assert restarted.next_alarm() == {"alarm_id": timer["timer_id"]}
    assert restarted.next_alarm() == {"alarm_id": timer["timer_id"]}  # Until played ACK.
    assert restarted.acknowledge(timer["timer_id"])
    assert restarted.acknowledge(timer["timer_id"])  # Lost ACK response can be retried.
    assert restarted.next_alarm() == {"alarm_id": None}
    assert store.path.stat().st_mode & 0o777 == 0o600


def test_cancel_and_stale_alarms_do_not_ring(timers):
    store, now = timers
    store.set_timer(5, "call-1")
    assert store.cancel_timers()["cancelled"] == 1
    now[0] += 6
    assert store.next_alarm() == {"alarm_id": None}
    store.set_timer(5, "call-2")
    now[0] += 306
    assert store.next_alarm() == {"alarm_id": None}
    assert store.list_timers()["timers"] == []


def test_duplicate_call_cannot_create_or_reset_timer(timers):
    store, now = timers
    first = store.set_timer(30, "same-call")
    now[0] += 10
    repeated = store.set_timer(500, "same-call")
    assert repeated["timer_id"] == first["timer_id"]
    assert repeated["remaining_seconds"] == 20
    assert len(store.list_timers()["timers"]) == 1


@pytest.mark.parametrize("duration", [0, -1, 86401, 1.5, True, "30", None])
def test_invalid_durations_have_no_side_effect(timers, duration):
    store, _ = timers
    assert not store.set_timer(duration, "bad-call")["ok"]
    assert store.list_timers()["timers"] == []


def test_timer_capacity_is_bounded(timers):
    store, _ = timers
    for i in range(8):
        assert store.set_timer(10, f"call-{i}")["ok"]
    assert not store.set_timer(10, "too-many")["ok"]


def test_alarm_routes_require_pairing_and_https_and_ack_playback(timers):
    store, now = timers
    timer = store.set_timer(1, "http-test")
    with TestClient(create_app(TOKEN, timer_store=store), base_url="https://testserver") as client:
        assert client.get("/alarms/next").status_code == 401
        assert client.post(f"/alarms/{timer['timer_id']}/ack").status_code == 401
        assert client.post(f"/alarms/{timer['timer_id']}/ack", headers=HEADERS).status_code == 409
        now[0] += 2
        assert client.get("/alarms/next", headers=HEADERS).json() == {"alarm_id": timer["timer_id"]}
        assert client.post(f"/alarms/{timer['timer_id']}/ack", headers=HEADERS).status_code == 200
        assert client.get("/alarms/next", headers=HEADERS).json() == {"alarm_id": None}
    with TestClient(create_app(TOKEN, timer_store=store)) as client:
        assert client.get("/alarms/next", headers=HEADERS).status_code == 426
        assert client.post(f"/alarms/{timer['timer_id']}/ack", headers=HEADERS).status_code == 426


def test_real_mcp_tool_discovery_calls_and_validation(timers):
    store, _ = timers

    async def scenario():
        async with TimerTools(store) as tools:
            assert {item["name"] for item in tools.definitions} == {"set_timer", "list_timers", "cancel_timers"}
            for name, arguments in [("unknown", {}), ("set_timer", {"duration_seconds": True}),
                                    ("set_timer", {"duration_seconds": "30"}),
                                    ("set_timer", {"duration_seconds": 30, "extra": 1})]:
                assert not (await tools.call(name, arguments, "invalid"))["ok"]
            assert store.list_timers()["timers"] == []
            result = await tools.call("set_timer", {"duration_seconds": 30}, "valid")
            assert result["ok"]
            assert len((await tools.call("list_timers", {}, "list"))["timers"]) == 1
            assert (await tools.call("cancel_timers", {}, "cancel"))["cancelled"] == 1

    asyncio.run(scenario())


def test_realtime_function_call_executes_mcp_once_then_speaks(timers, monkeypatch):
    store, _ = timers
    monkeypatch.setenv("OPENAI_API_KEY", "sk-unit-test-placeholder")
    call = {"type": "response.done", "response": {"status": "completed", "output": [
        {"type": "function_call", "name": "set_timer", "call_id": "call-once",
         "arguments": json.dumps({"duration_seconds": 30})}]}}
    socket = FakeSocket([
        {"type": "session.created"}, {"type": "session.updated"},
        {"type": "response.output_audio.delta", "delta": base64.b64encode(b"stale!").decode()},
        call, call,  # A duplicate completion must not create a second timer.
        {"type": "response.output_audio.delta", "delta": base64.b64encode(b"\0\0" * 500).decode()},
        {"type": "response.done", "response": {"status": "completed"}},
    ])

    async def scenario():
        async with TimerTools(store) as tools:
            return await openai_reply(b"\0\0" * 3200, connector=lambda *a, **k: socket, tools=tools)

    assert asyncio.run(scenario()) == b"\0\0" * 500
    assert len(store.list_timers()["timers"]) == 1
    outputs = [item for item in socket.sent if item["type"] == "conversation.item.create"]
    assert len(outputs) == 1
    assert json.loads(outputs[0]["item"]["output"])["ok"]
    assert socket.sent[-1] == {"type": "response.create", "response": {
        "output_modalities": ["audio"], "tool_choice": "none"}}
    assert len(socket.sent[0]["session"]["tools"]) == 3


def test_default_voice_route_keeps_missing_key_error_actionable(timers, monkeypatch):
    store, _ = timers
    monkeypatch.delenv("OPENAI_API_KEY", raising=False)
    with TestClient(create_app(TOKEN, timer_store=store), base_url="https://testserver") as client:
        response = client.post("/audio/assistant", headers=HEADERS, content=b"\0\0" * 1600)
        assert response.status_code == 502
        assert "not configured" in response.text
