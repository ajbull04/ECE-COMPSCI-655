import asyncio
import io
import json

import httpx
import httpx2 as vision_httpx
import pytest
from PIL import Image

from backend.actuators import Actuators
from backend.app import create_app
from backend.camera import Camera, FRAME_BYTES, SceneFormatError, inspect_scene, parse_scene, rgb565_jpeg
from backend.timer_tools import TimerTools
from backend.timers import TimerStore
from backend.voice import VoiceError
from scripts.configure_camera import configure
from tests.test_audio import TOKEN

AUTH = {"Authorization": f"Bearer {TOKEN}"}
RAW = b"\xf8\x00" * (320 * 240)  # Big-endian RGB565 red.


def test_raw_frame_conversion_dimensions_channels_and_bounds():
    image = Image.open(io.BytesIO(rgb565_jpeg(RAW)))
    assert image.size == (320, 240)
    r, g, b = image.getpixel((100, 100))
    assert r > 240 and g < 10 and b < 10
    with pytest.raises(ValueError):
        rgb565_jpeg(RAW[:-2])


def test_snapshot_upload_request_binding_ack_and_ram_cleanup(tmp_path):
    async def scenario():
        service = Actuators()
        camera = Camera(service)
        app = create_app(TOKEN, actuators=service, camera=camera, timer_store=TimerStore(tmp_path / "timers.db"))
        capabilities = {"servo_enabled": False, "calibrated": False, "camera_enabled": True, "head_enabled": False}
        async with httpx.AsyncClient(transport=httpx.ASGITransport(app=app), base_url="https://testserver") as client:
            assert (await client.post("/camera/snapshot")).status_code == 401
            assert (await client.post("http://testserver/camera/snapshot", headers=AUTH)).status_code == 426
            await client.post("/actuators/poll", headers=AUTH, json=capabilities)
            task = asyncio.create_task(client.post("/camera/snapshot", headers=AUTH))
            await service.queued.wait()
            command = (await client.post("/actuators/poll", headers=AUTH, json=capabilities)).json()
            assert command["action"] == "camera_capture"
            headers = {**AUTH, "Content-Type": "application/octet-stream", "X-Camera-Format": "rgb565be_320x240"}
            assert (await client.post("/camera/frames/wrong-id", headers=headers, content=RAW)).status_code == 409
            url = f"/camera/frames/{command['command_id']}"
            assert (await client.post(url, headers=headers, content=RAW + b"aa")).status_code == 413
            assert (await client.post(url, headers=headers, content=RAW)).status_code == 200
            assert not task.done()  # Image receipt alone is not a playback/operation ACK.
            await client.post(f"/actuators/{command['command_id']}/ack", headers=AUTH,
                              json={"status": "ok", "error": "none"})
            response = await task
            assert response.status_code == 200 and response.content.startswith(b"\xff\xd8")
            assert response.headers["cache-control"] == "no-store"
            assert camera.frame is None
            assert (await client.post(url, headers=headers, content=RAW)).status_code == 409

    asyncio.run(scenario())


def test_camera_failure_never_returns_stale_image():
    async def scenario():
        service = Actuators()
        service.poll(False, False, True, False)
        camera = Camera(service)
        task = asyncio.create_task(camera.capture("bad-capture"))
        await service.queued.wait()
        command = service.poll(False, False, True, False)
        camera.accept_frame(command["command_id"], RAW)
        service.acknowledge(command["command_id"], "error", "camera_failed")
        with pytest.raises(VoiceError, match="camera_failed"):
            await task
        assert camera.frame is None

    asyncio.run(scenario())


def vision_client(handler):
    return lambda **kwargs: vision_httpx.AsyncClient(transport=vision_httpx.MockTransport(handler), **kwargs)


def scene_response(scene):
    return {"status": "completed", "output": [{"type": "message", "content": [
        {"type": "output_text", "text": json.dumps(scene)}]}]}


def test_vision_uses_responses_image_input_and_enforced_schema(monkeypatch):
    monkeypatch.setenv("OPENAI_API_KEY", "sk-unit-test-only")
    monkeypatch.setenv("DESK_OPENAI_MODEL", "gpt-realtime-2.1-mini")
    monkeypatch.delenv("DESK_VISION_MODEL", raising=False)
    scene = {"description": "One person on the left.", "people_count": 1, "person_position": "left"}
    calls = []

    def handler(request):
        calls.append(request)
        assert str(request.url) == "https://api.openai.com/v1/responses"
        assert request.headers["Authorization"] == "Bearer sk-unit-test-only"
        body = json.loads(request.content)
        assert body["model"] == "gpt-6.1-terra"  # Independent of the working voice model.
        assert body["store"] is False
        assert body["reasoning"] == {"effort": "none"}
        assert body["text"]["format"]["type"] == "json_schema"
        assert body["text"]["format"]["strict"] is True
        schema = body["text"]["format"]["schema"]
        assert set(schema["required"]) == {"description", "people_count", "person_position"}
        assert schema["additionalProperties"] is False
        content = body["input"][0]["content"]
        assert content[1]["type"] == "input_image"
        assert content[1]["image_url"].startswith("data:image/jpeg;base64,")
        return vision_httpx.Response(200, json=scene_response(scene))

    result = asyncio.run(inspect_scene(b"fake-jpeg", "What is visible?", client_factory=vision_client(handler)))
    assert result == scene
    assert len(calls) == 1


def test_scene_parser_accepts_json_fencing_but_rejects_invalid_counts_safely():
    scene = {"description": "A desk.", "people_count": 0, "person_position": "unknown"}
    assert parse_scene("```json\n" + json.dumps(scene) + "\n```") == scene
    assert parse_scene(json.dumps({**scene, "people_count": None}))["people_count"] is None
    with pytest.raises(SceneFormatError, match="people_count") as exc:
        parse_scene(json.dumps({**scene, "people_count": "SECRET-count"}))
    assert "SECRET" not in str(exc.value)
    with pytest.raises(SceneFormatError, match="empty_text"):
        parse_scene("")


@pytest.mark.parametrize("response, message", [
    ({"status": "incomplete", "output": []}, "incomplete"),
    ({"status": "completed", "output": [{"type": "message", "content": [
        {"type": "refusal", "refusal": "PRIVATE SCENE"}]}]}, "declined"),
    ({"status": "completed", "output": []}, "empty_text"),
    ({"status": "completed", "output": [{"type": "message", "content": [
        {"type": "output_text", "text": "PRIVATE non-JSON"}]}]}, "json_invalid"),
])
def test_vision_rejects_refusal_incomplete_or_bad_output_without_retry(monkeypatch, response, message):
    monkeypatch.setenv("OPENAI_API_KEY", "sk-unit-test-only")
    calls = []

    def handler(request):
        calls.append(request)
        return vision_httpx.Response(200, json=response)

    with pytest.raises(VoiceError, match=message) as exc:
        asyncio.run(inspect_scene(b"fake", "Question", client_factory=vision_client(handler)))
    assert "PRIVATE" not in str(exc.value)
    assert len(calls) == 1


def test_vision_http_error_preserves_model_reason_without_secret(monkeypatch):
    monkeypatch.setenv("OPENAI_API_KEY", "sk-unit-test-only")
    def handler(request):
        return vision_httpx.Response(404, json={"error": {"code": "model_not_found", "message": "SECRET"}})
    with pytest.raises(VoiceError, match="HTTP 404: model_not_found") as exc:
        asyncio.run(inspect_scene(b"fake", "Question", client_factory=vision_client(handler)))
    assert "SECRET" not in str(exc.value)


def test_vision_invalid_schema_result_never_becomes_a_detection(monkeypatch):
    monkeypatch.setenv("OPENAI_API_KEY", "sk-unit-test-only")
    invalid = {"description": "PRIVATE SCENE", "people_count": "SECRET", "person_position": "unknown"}
    def handler(request):
        return vision_httpx.Response(200, json=scene_response(invalid))
    with pytest.raises(VoiceError, match="people_count:int_type") as exc:
        asyncio.run(inspect_scene(b"fake", "Question", client_factory=vision_client(handler)))
    assert "PRIVATE" not in str(exc.value) and "SECRET" not in str(exc.value)


def test_vision_timeout_and_size_are_bounded(monkeypatch):
    monkeypatch.setenv("OPENAI_API_KEY", "sk-unit-test-only")
    def timeout(request):
        raise vision_httpx.ReadTimeout("PRIVATE provider data")
    with pytest.raises(VoiceError, match="timed out"):
        asyncio.run(inspect_scene(b"fake", "Question", client_factory=vision_client(timeout)))
    def oversized(request):
        return vision_httpx.Response(200, content=b"x" * 65537)
    with pytest.raises(VoiceError, match="size limit"):
        asyncio.run(inspect_scene(b"fake", "Question", client_factory=vision_client(oversized)))


class ScanCamera(Camera):
    def __init__(self, scenes):
        self.views = iter(scenes)
        self.moves, self.captures = [], 0
        super().__init__(None, inspector=self.inspect)

    async def inspect(self, jpeg, question):
        result = next(self.views)
        if isinstance(result, Exception):
            raise result
        return {"description": "Test scene", "people_count": result, "person_position": "center" if result == 1 else "unknown"}

    async def move(self, yaw, pitch, call_id):
        self.moves.append((yaw, pitch))
        return {"ok": True}

    async def capture(self, call_id):
        self.captures += 1
        return b"fake-jpeg"


def test_search_stops_when_one_or_multiple_people_visible():
    for counts, expected_frames in [([1], 1), ([0, 1], 2), ([0, 2], 2)]:
        camera = ScanCamera(counts)
        result = asyncio.run(camera.find_person("search"))
        assert result["ok"]
        assert camera.captures == expected_frames
        assert result["found"] == (counts[-1] == 1)
        assert result["multiple_people"] == (counts[-1] > 1)
        assert len(camera.moves) == expected_frames


def test_search_is_bounded_and_returns_center_if_not_found():
    camera = ScanCamera([0, 0, 0])
    result = asyncio.run(camera.find_person("search"))
    assert result["ok"] and not result["found"]
    assert camera.captures == 3
    assert camera.moves == [(0, 15), (-25, 15), (25, 15), (0, 15)]
    failed = ScanCamera([VoiceError("Vision unavailable")])
    assert not asyncio.run(failed.find_person("search"))["ok"]
    assert len(failed.moves) == 1  # No further movement on vision error.
    uncertain = ScanCamera([None])
    assert not asyncio.run(uncertain.find_person("uncertain"))["ok"]
    assert len(uncertain.moves) == 1  # Unassessable does not mean zero people.


def test_mcp_camera_tools_are_explicit_and_validate_motion(tmp_path):
    async def scenario():
        camera = ScanCamera([1, 1])
        async with TimerTools(TimerStore(tmp_path / "timers.db"), camera=camera) as tools:
            names = {item["name"] for item in tools.definitions}
            assert {"look_at_scene", "move_camera", "find_person", "find_person_wide"} <= names
            assert not (await tools.call("move_camera", {"yaw": 76, "pitch": 15}, "bad"))["ok"]
            assert not (await tools.call("move_camera", {"yaw": True, "pitch": 15}, "bad"))["ok"]
            assert camera.moves == []
            assert (await tools.call("look_at_scene", {"question": "What is there?"}, "look"))["ok"]
            assert (await tools.call("find_person", {}, "find"))["found"]

    asyncio.run(scenario())


def test_camera_config_preserves_lamp_voice_and_network_and_can_disable(tmp_path):
    config = tmp_path / "sdkconfig"
    config.write_text('CONFIG_DESK_AUDIO_ASSISTANT_ENABLE=y\nCONFIG_DESK_LAMP_SERVO_ENABLE=y\n'
                      'CONFIG_DESK_WIFI_SSID="TestNet"\nCONFIG_DESK_AUDIO_VOLUME=75\n')
    configure(config)
    text = config.read_text()
    assert "CONFIG_DESK_CAMERA_ENABLE=y" in text
    assert "# CONFIG_DESK_HEAD_ENABLE is not set" in text
    assert "CONFIG_SPIRAM_MODE_QUAD=y" in text
    assert "CONFIG_SCCB_HARDWARE_I2C_DRIVER_NEW=y" in text
    assert 'CONFIG_DESK_WIFI_SSID="TestNet"' in text
    assert "CONFIG_DESK_LAMP_SERVO_ENABLE=y" in text
    assert "CONFIG_DESK_AUDIO_VOLUME=75" in text
    configure(config, motion=True)
    assert "CONFIG_DESK_HEAD_ENABLE=y" in config.read_text()
    configure(config, enabled=False)
    assert "# CONFIG_DESK_CAMERA_ENABLE is not set" in config.read_text()
    assert "# CONFIG_SPIRAM is not set" in config.read_text()


def test_wide_search_bounded_early_stop_and_uncertainty():
    camera = ScanCamera([0] * 5)
    result = asyncio.run(camera.find_person("wide", wide=True))
    assert result["ok"] and not result["found"] and camera.captures == 5
    assert camera.moves == [(0, 15), (-35, 15), (35, 15), (-70, 15), (70, 15), (0, 15)]
    for last in (1, 2, None, VoiceError("Unavailable")):
        camera = ScanCamera([0, 0, last])
        result = asyncio.run(camera.find_person("wide", wide=True))
        assert len(camera.moves) == 3 and camera.captures == 3
        assert result["ok"] == (last in (1, 2))
        if last in (1, 2):
            assert result["found"] == (last == 1)
            assert result["yaw"] == 35


def test_wide_search_mcp_tool_routes_to_wide_scan(tmp_path):
    async def scenario():
        camera = ScanCamera([0, 0, 0, 1])
        async with TimerTools(TimerStore(tmp_path / "timers.db"), camera=camera) as tools:
            result = await tools.call("find_person_wide", {}, "wide-tool")
            assert result["ok"] and result["found"] and result["yaw"] == -70
            assert len(camera.moves) == 4
    asyncio.run(scenario())
