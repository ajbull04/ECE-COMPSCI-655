import asyncio

import httpx
import pytest
from pydantic import ValidationError

from backend.actuators import Actuators
from backend.app import create_app
from backend.motion import MotionReport, MotionStatus
from backend.timer_tools import TimerTools
from backend.timers import TimerStore
from tests.test_audio import TOKEN

AUTH = {"Authorization": f"Bearer {TOKEN}"}


def test_motion_reading_ages_without_refreshing_it_and_stale_data_is_unknown():
    now = [100.0]
    status = MotionStatus(clock=lambda: now[0])
    assert status.status()["state"] == "unavailable"
    status.update(MotionReport(state="ready", motion=False, last_motion_age_ms=55000))
    assert status.status()["last_motion_seconds_ago"] == 55
    assert status.status()["recent_motion_detected"] is True
    now[0] = 106
    assert status.status()["last_motion_seconds_ago"] == 61
    assert status.status()["recent_motion_detected"] is False
    assert status.status()["report_age_seconds"] == 6
    now[0] = 110.01
    result = status.status()
    assert result["state"] == "stale" and not result["ok"]
    assert result["sensor_state"] == "ready"
    assert result["motion_detected"] is None
    assert result["recent_motion_detected"] is None
    assert result["last_motion_seconds_ago"] is None
    assert result["occupancy"] == "unknown"
    status.update(MotionReport(state="ready", motion=True, last_motion_age_ms=100))
    assert status.status()["state"] == "ready"
    assert status.status()["motion_detected"] is True
    assert status.status()["last_motion_seconds_ago"] == 0.1


@pytest.mark.parametrize("state", ["disabled", "warming_up", "error"])
def test_unavailable_sensor_never_claims_no_motion_or_occupancy(state):
    status = MotionStatus()
    status.update(MotionReport(state=state))
    result = status.status()
    assert result["state"] == state and result["ok"] is False
    assert result["motion_detected"] is None
    assert result["recent_motion_detected"] is None
    assert result["occupancy"] == "unknown"


def test_no_motion_history_is_not_an_invented_timestamp_and_legacy_poll_clears_it():
    service = Actuators()
    service.poll(False, False, presence=MotionReport(state="ready", motion=False))
    assert service.motion.status()["ok"] is True
    assert service.motion.status()["last_motion_seconds_ago"] is None
    service.poll(False, False)  # Older firmware has no PIR report.
    assert service.motion.status()["state"] == "unavailable"
    assert Actuators().motion.status()["state"] == "unavailable"  # Backend restart.


@pytest.mark.parametrize("data", [
    {"state": "ready"},
    {"state": "ready", "motion": "false"},
    {"state": "ready", "motion": 1, "last_motion_age_ms": 0},
    {"state": "ready", "motion": True},
    {"state": "ready", "motion": False, "last_motion_age_ms": -1},
    {"state": "ready", "motion": False, "last_motion_age_ms": True},
    {"state": "ready", "motion": False, "last_motion_age_ms": "10"},
    {"state": "ready", "motion": False, "last_motion_age_ms": 1.5},
    {"state": "warming_up", "motion": False},
    {"state": "disabled", "last_motion_age_ms": 20},
    {"state": "unknown"},
    {"state": "ready", "motion": False, "occupancy": "present"},
])
def test_motion_report_rejects_coercion_invalid_ages_and_inconsistent_states(data):
    with pytest.raises(ValidationError):
        MotionReport.model_validate(data)


def test_sensor_route_auth_https_legacy_support_and_motion_does_not_dispatch_actions(tmp_path):
    async def scenario():
        service = Actuators()
        app = create_app(TOKEN, actuators=service, timer_store=TimerStore(tmp_path / "timers.db"))
        async with httpx.AsyncClient(transport=httpx.ASGITransport(app=app), base_url="https://testserver") as client:
            assert (await client.get("/sensors/motion")).status_code == 401
            assert (await client.get("http://testserver/sensors/motion", headers=AUTH)).status_code == 426
            assert (await client.get("/sensors/motion", headers=AUTH)).json()["state"] == "unavailable"
            caps = {"servo_enabled": True, "calibrated": True,
                    "presence": {"state": "ready", "motion": True, "last_motion_age_ms": 0}}
            assert (await client.post("/actuators/poll", json=caps)).status_code == 401
            assert service.motion.status()["state"] == "unavailable"
            assert (await client.post("/actuators/poll", headers=AUTH, json=caps)).json() == {"command_id": None}
            result = await client.get("/sensors/motion", headers=AUTH)
            assert result.headers["cache-control"] == "no-store"
            assert result.json()["motion_detected"] is True
            assert result.json()["occupancy"] == "unknown"
            assert service.current is None and not service.queued.is_set()
            # Adding telemetry must not interfere with acknowledged actuator dispatch.
            task = asyncio.create_task(client.post("/actuators/light", headers=AUTH, json={"state": "on"}))
            await service.queued.wait()
            cmd = (await client.post("/actuators/poll", headers=AUTH, json=caps)).json()
            assert cmd["action"] == "set_desk_light"
            await client.post(f"/actuators/{cmd['command_id']}/ack", headers=AUTH, json={"status": "ok"})
            assert (await task).json()["ok"]
            caps["presence"] = {"state": "ready", "motion": "yes"}
            assert (await client.post("/actuators/poll", headers=AUTH, json=caps)).status_code == 422
            assert service.motion.status()["motion_detected"] is True  # Invalid input cannot replace valid data.
            del caps["presence"]
            assert (await client.post("/actuators/poll", headers=AUTH, json=caps)).status_code == 200
            assert (await client.get("/sensors/motion", headers=AUTH)).json()["state"] == "unavailable"
    asyncio.run(scenario())


def test_real_mcp_tool_reads_shared_state_reports_stale_and_never_queues_motion(tmp_path):
    async def scenario():
        now = [100.0]
        service = Actuators(clock=lambda: now[0])
        store = TimerStore(tmp_path / "timers.db")
        async with TimerTools(store, actuators=service) as tools:
            definition = next(item for item in tools.definitions if item["name"] == "get_motion_status")
            assert not definition["parameters"].get("properties")
            assert not (await tools.call("get_motion_status", {"activate": True}, "bad"))["ok"]
            assert (await tools.call("get_motion_status", {}, "before"))["state"] == "unavailable"
            service.poll(False, False, presence=MotionReport(state="ready", motion=False, last_motion_age_ms=12000))
            now[0] = 103
            result = await tools.call("get_motion_status", {}, "read")
            assert result["ok"] and result["last_motion_seconds_ago"] == 15
            now[0] = 111
            result = await tools.call("get_motion_status", {}, "stale")
            assert not result["ok"] and result["state"] == "stale"
            assert result["motion_detected"] is None and result["occupancy"] == "unknown"
            assert service.current is None and not service.queued.is_set()
            assert not store.list_timers()["timers"]
        async with TimerTools(store) as tools:
            assert "get_motion_status" not in {item["name"] for item in tools.definitions}
    asyncio.run(scenario())
