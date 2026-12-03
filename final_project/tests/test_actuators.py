import asyncio

import httpx
import pytest

from backend.actuators import Actuators
from backend.app import create_app
from backend.timer_tools import TimerTools
from backend.timers import TimerStore
from scripts.configure_servo import configure
from tests.test_audio import TOKEN

HEADERS = {"Authorization": f"Bearer {TOKEN}"}


def test_offline_disabled_and_uncalibrated_commands_never_queue():
    async def scenario():
        service = Actuators()
        assert "offline" in (await service.execute("set_desk_light", {"state": "on"}, "offline"))["error"]
        service.poll(False, False)
        assert "disabled" in (await service.execute("servo_test", {"angle": 90}, "disabled"))["error"]
        service.poll(True, False)
        assert "not calibrated" in (await service.execute("set_desk_light", {"state": "on"}, "uncalibrated"))["error"]
        for angle in (True, "90", 90.5, -1, 181):
            assert not (await service.execute("servo_test", {"angle": angle}, "invalid"))["ok"]
        assert not service.queued.is_set()
        assert service.current is None

    asyncio.run(scenario())


def test_dispatch_once_ack_then_duplicate_call_cannot_repeat_motion():
    async def scenario():
        service = Actuators()
        service.poll(True, True)
        pending = asyncio.create_task(service.execute("set_desk_light", {"state": "on"}, "same-call"))
        await service.queued.wait()
        assert not pending.done()  # No confirmation until the hardware ACK.
        command = service.poll(True, True)
        assert command["action"] == "set_desk_light" and command["state"] == "on"
        assert service.poll(True, True) == {"command_id": None}
        assert service.acknowledge(command["command_id"], "ok", "none")
        result = await pending
        assert result["ok"] and "lamp power is not measured" in result["verification"]
        assert service.acknowledge(command["command_id"], "ok", "none")
        assert await service.execute("set_desk_light", {"state": "on"}, "same-call") == result
        assert not (await service.execute("set_desk_light", {"state": "off"}, "same-call"))["ok"]
        assert not service.queued.is_set()

    asyncio.run(scenario())


def test_lost_ack_reports_unknown_and_never_redelivers_or_claims_success():
    async def scenario():
        service = Actuators(timeout=0.02)
        service.poll(True, True)
        task = asyncio.create_task(service.execute("set_desk_light", {"state": "off"}, "lost-ack"))
        await service.queued.wait()
        command = service.poll(True, True)
        result = await task
        assert not result["ok"] and "unknown" in result["error"]
        assert service.poll(True, True) == {"command_id": None}
        assert service.acknowledge(command["command_id"], "ok", "none")
        assert await service.execute("set_desk_light", {"state": "off"}, "lost-ack") == result

    asyncio.run(scenario())


def test_uncollected_or_cancelled_command_cannot_play_after_reconnect():
    async def scenario():
        service = Actuators(timeout=0.01)
        service.poll(True, True)
        result = await service.execute("servo_test", {"angle": 90}, "never-collected")
        assert not result["ok"] and "did not collect" in result["error"]
        assert service.poll(True, True) == {"command_id": None}
        task = asyncio.create_task(service.execute("servo_test", {"angle": 95}, "cancelled"))
        await service.queued.wait()
        task.cancel()
        with pytest.raises(asyncio.CancelledError):
            await task
        assert service.poll(True, True) == {"command_id": None}

    asyncio.run(scenario())


def test_ack_of_failed_motion_does_not_confirm_light():
    async def scenario():
        service = Actuators()
        service.poll(True, True)
        task = asyncio.create_task(service.execute("set_desk_light", {"state": "on"}, "failed"))
        await service.queued.wait()
        assert not service.acknowledge("unknown-id", "ok", "none")
        assert not (await service.execute("servo_test", {"angle": 95}, "busy"))["ok"]
        command = service.poll(True, True)
        assert service.acknowledge(command["command_id"], "error", "motion_failed")
        result = await task
        assert result["ok"] is False and result["error"] == "motion_failed"

    asyncio.run(scenario())


def test_https_routes_auth_validation_and_manual_test(tmp_path):
    async def scenario():
        service = Actuators()
        app = create_app(TOKEN, actuators=service, timer_store=TimerStore(tmp_path / "timers.sqlite3"))
        transport = httpx.ASGITransport(app=app)
        async with httpx.AsyncClient(transport=transport, base_url="https://testserver") as client:
            capabilities = {"servo_enabled": True, "calibrated": False}
            assert (await client.post("/actuators/poll", json=capabilities)).status_code == 401
            assert (await client.post("http://testserver/actuators/poll", headers=HEADERS,
                                      json=capabilities)).status_code == 426
            assert (await client.post("/actuators/servo-test", headers=HEADERS, json={"angle": True})).status_code == 422
            assert (await client.post("/actuators/light", headers=HEADERS, json={"state": "toggle"})).status_code == 422
            await client.post("/actuators/poll", headers=HEADERS, json=capabilities)
            task = asyncio.create_task(client.post("/actuators/servo-test", headers=HEADERS, json={"angle": 95}))
            await service.queued.wait()
            command = (await client.post("/actuators/poll", headers=HEADERS, json=capabilities)).json()
            assert command["angle"] == 95
            ack = await client.post(f"/actuators/{command['command_id']}/ack", headers=HEADERS,
                                    json={"status": "ok", "error": "none"})
            assert ack.status_code == 200
            assert (await task).json()["ok"]

    asyncio.run(scenario())


def test_real_mcp_light_tool_waits_for_device_and_never_exposes_test_angles(tmp_path):
    async def scenario():
        service = Actuators()
        service.poll(True, True)
        async with TimerTools(TimerStore(tmp_path / "timers.sqlite3"), actuators=service) as tools:
            names = {item["name"] for item in tools.definitions}
            assert "set_desk_light" in names and "servo_test" not in names
            assert not (await tools.call("set_desk_light", {"state": "toggle"}, "bad"))["ok"]
            task = asyncio.create_task(tools.call("set_desk_light", {"state": "on"}, "mcp-light"))
            await service.queued.wait()
            assert not task.done()
            command = service.poll(True, True)
            service.acknowledge(command["command_id"], "ok", "none")
            assert (await task)["ok"]

    asyncio.run(scenario())


def test_configure_servo_preserves_credentials_and_requires_measured_angles(tmp_path):
    path = tmp_path / "sdkconfig"
    path.write_text('CONFIG_DESK_WIFI_SSID="TestNet"\nCONFIG_DESK_AUDIO_ASSISTANT_ENABLE=y\n'
                    'CONFIG_DESK_AUDIO_VOLUME=75\nCONFIG_DESK_DEVICE_TOKEN="dummy-unit-test-token-only"\n')
    configure(path)
    result = path.read_text()
    assert "CONFIG_DESK_LAMP_SERVO_ENABLE=y" in result
    assert "# CONFIG_DESK_LAMP_CALIBRATED is not set" in result
    assert 'CONFIG_DESK_WIFI_SSID="TestNet"' in result
    assert 'CONFIG_DESK_DEVICE_TOKEN="dummy-unit-test-token-only"' in result
    assert "CONFIG_DESK_AUDIO_VOLUME=75" in result
    with pytest.raises(ValueError, match="explicit"):
        configure(path, calibrated=True)
    with pytest.raises(ValueError, match="bounds"):
        configure(path, calibrated=True, rest=90, on=10, off=100)
    assert path.read_text() == result  # Failed validation doesn't mutate the config.
    configure(path, calibrated=True, rest=90, on=82, off=103)
    assert "CONFIG_DESK_LAMP_CALIBRATED=y" in path.read_text()
    assert path.stat().st_mode & 0o777 == 0o600


def test_direct_servo_calibration_needs_only_two_distinct_measured_endpoints(tmp_path):
    path = tmp_path / "sdkconfig"
    path.write_text('CONFIG_DESK_AUDIO_ASSISTANT_ENABLE=y\nCONFIG_DESK_HEAD_ENABLE=y\n'
                    'CONFIG_DESK_WIFI_SSID="TestNet"\n')
    before = path.read_text()
    with pytest.raises(ValueError, match="explicit"):
        configure(path, calibrated=True, direct=True, off=60)
    with pytest.raises(ValueError, match="bounds"):
        configure(path, calibrated=True, direct=True, maximum=180, on=185, off=60)
    with pytest.raises(ValueError, match="differ"):
        configure(path, calibrated=True, direct=True, maximum=180, on=60, off=60)
    assert path.read_text() == before
    configure(path, calibrated=True, direct=True, minimum=60, maximum=180, on=180, off=60)
    text = path.read_text()
    for expected in ('CONFIG_DESK_LAMP_DIRECT=y', 'CONFIG_DESK_LAMP_CALIBRATED=y',
                     'CONFIG_DESK_LAMP_ON_ANGLE=180', 'CONFIG_DESK_LAMP_OFF_ANGLE=60',
                     'CONFIG_DESK_HEAD_ENABLE=y', 'CONFIG_DESK_WIFI_SSID="TestNet"'):
        assert expected in text
