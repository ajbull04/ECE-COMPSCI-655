import pytest
from fastapi.testclient import TestClient
from starlette.websockets import WebSocketDisconnect

from backend.app import create_app

TOKEN = "test-only-device-token-123456789"
HEADERS = {"Authorization": f"Bearer {TOKEN}"}


@pytest.fixture
def client():
    with TestClient(create_app(TOKEN)) as client:
        yield client


def register(ws, device_id="stackchan-test"):
    ws.send_json({"type": "hello", "protocol": 1, "device_id": device_id})
    assert ws.receive_json()["type"] == "hello_ack"


def acknowledge(ws, command, status="ok"):
    ws.send_json({"type": "ack", "command_id": command["command_id"], "status": status})
    # The heartbeat is a processing barrier before inspecting state over HTTP.
    ws.send_json({"type": "event", "name": "heartbeat"})
    assert ws.receive_json()["type"] == "heartbeat_ack"


def test_authentication(client):
    assert client.get("/health").status_code == 200
    assert client.get("/devices").status_code == 401
    with pytest.raises(WebSocketDisconnect):
        with client.websocket_connect("/device"):
            pass


def test_button_roundtrip_and_ack(client):
    with client.websocket_connect("/device", headers=HEADERS) as ws:
        register(ws)
        for event, face in [("ptt_pressed", "listening"), ("ptt_released", "idle")]:
            ws.send_json({"type": "event", "name": event})
            command = ws.receive_json()
            assert command["args"] == {"state": face}
            acknowledge(ws, command)
            state = client.get("/devices", headers=HEADERS).json()["stackchan-test"]
            assert state["reported_face"] == face
            assert state["pending_commands"] == 0


def test_http_command_is_not_confirmed_until_device_ack(client):
    with client.websocket_connect("/device", headers=HEADERS) as ws:
        register(ws)
        response = client.post("/devices/stackchan-test/commands", headers=HEADERS,
                               json={"name": "set_face", "args": {"state": "thinking"}})
        assert response.status_code == 202
        command = ws.receive_json()
        assert response.json()["command_id"] == command["command_id"]
        state = client.get("/devices", headers=HEADERS).json()["stackchan-test"]
        assert state["reported_face"] is None
        acknowledge(ws, command, "error")
        state = client.get("/devices", headers=HEADERS).json()["stackchan-test"]
        assert state["reported_face"] is None
        assert state["last_result"]["status"] == "error"


def test_rejects_invalid_face_and_offline_device(client):
    url = "/devices/missing/commands"
    assert client.post(url, headers=HEADERS, json={"name": "set_face", "args": {"state": "idle"}}).status_code == 404
    assert client.post(url, headers=HEADERS, json={"name": "set_face", "args": {"state": "arbitrary"}}).status_code == 422


def test_invalid_protocol_closes_connection(client):
    with client.websocket_connect("/device", headers=HEADERS) as ws:
        register(ws)
        ws.send_json({"type": "event", "name": "invented_event"})
        with pytest.raises(WebSocketDisconnect):
            ws.receive_json()


def test_duplicate_device_does_not_remove_original(client):
    with client.websocket_connect("/device", headers=HEADERS) as original:
        register(original)
        with client.websocket_connect("/device", headers=HEADERS) as duplicate:
            duplicate.send_json({"type": "hello", "protocol": 1, "device_id": "stackchan-test"})
            with pytest.raises(WebSocketDisconnect):
                duplicate.receive_json()
        original.send_json({"type": "event", "name": "heartbeat"})
        assert original.receive_json()["type"] == "heartbeat_ack"
        assert "stackchan-test" in client.get("/devices", headers=HEADERS).json()


def test_startup_requires_token():
    with pytest.raises(RuntimeError, match="DESK_DEVICE_TOKEN"):
        with TestClient(create_app("short")):
            pass
