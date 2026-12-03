import asyncio
import base64
import json
import struct
from types import SimpleNamespace

import httpx
import pytest
from fastapi.testclient import TestClient
from websockets.exceptions import InvalidStatus

from backend.app import create_app
from backend.voice import MAX_REPLY_BYTES, VoiceError, openai_reply, pcm_16_to_24
from scripts.configure_openai import load_openai_config
from scripts.pair_stackchan import configure
from scripts.setup_tls import setup
from tests.test_audio import HEADERS, TOKEN


class FakeSocket:
    def __init__(self, events):
        self.events = iter(events)
        self.sent = []

    async def __aenter__(self):
        return self

    async def __aexit__(self, *args):
        pass

    async def send(self, value):
        self.sent.append(json.loads(value))

    async def recv(self):
        return json.dumps(next(self.events))


def test_realtime_exchange_uses_ptt_and_preserves_pcm(monkeypatch):
    monkeypatch.setenv("OPENAI_API_KEY", "sk-unit-test-placeholder")
    pcm = struct.pack("<4h", 0, 3000, 6000, 9000)
    assert struct.unpack("<6h", pcm_16_to_24(pcm)) == (0, 2000, 4000, 6000, 8000, 9000)
    reply = b"\x00\x80\xff\x7f" * 200
    socket = FakeSocket([
        {"type": "session.created"}, {"type": "session.updated"},
        {"type": "response.output_audio.delta", "delta": base64.b64encode(reply[:303]).decode()},
        {"type": "response.output_audio.delta", "delta": base64.b64encode(reply[303:]).decode()},
        {"type": "response.done", "response": {"status": "completed"}},
    ])

    def connector(url, **kwargs):
        assert url.startswith("wss://api.openai.com/v1/realtime?model=")
        assert kwargs["additional_headers"]["Authorization"] == "Bearer sk-unit-test-placeholder"
        return socket

    assert asyncio.run(openai_reply(pcm, connector=connector)) == reply
    settings = socket.sent[0]["session"]
    assert settings["audio"]["input"]["turn_detection"] is None
    assert settings["audio"]["output"]["format"]["rate"] == 24000
    assert [item["type"] for item in socket.sent[1:]] == [
        "input_audio_buffer.append", "input_audio_buffer.commit", "response.create"]
    assert base64.b64decode(socket.sent[1]["audio"]) == pcm_16_to_24(pcm)


@pytest.mark.parametrize("events, message", [
    ([{"type": "error", "error": {"message": "SECRET"}}], "rejected"),
    ([{"type": "response.done", "response": {"status": "failed"}}], "complete"),
    ([{"type": "response.done", "response": {"status": "completed"}}], "playable"),
    ([{"type": "response.output_audio.delta", "delta": base64.b64encode(b"\0" * (MAX_REPLY_BYTES + 2)).decode()}], "30-second"),
])
def test_realtime_rejects_failed_empty_or_oversized_replies(monkeypatch, events, message):
    monkeypatch.setenv("OPENAI_API_KEY", "sk-unit-test-placeholder")
    socket = FakeSocket([{"type": "session.created"}, {"type": "session.updated"}] + events)
    with pytest.raises(VoiceError, match=message) as exc:
        asyncio.run(openai_reply(b"\0\0" * 1600, connector=lambda *a, **k: socket))
    assert "SECRET" not in str(exc.value)


def test_missing_key_never_contacts_provider(monkeypatch):
    monkeypatch.delenv("OPENAI_API_KEY", raising=False)
    with pytest.raises(VoiceError, match="not configured"):
        asyncio.run(openai_reply(b"\0\0" * 1600, connector=lambda *a, **k: pytest.fail("Network call")))


def test_provider_timeout_returns_safe_error(monkeypatch):
    monkeypatch.setenv("OPENAI_API_KEY", "sk-unit-test-placeholder")

    def connector(*args, **kwargs):
        raise TimeoutError("private provider diagnostic")

    with pytest.raises(VoiceError, match="timed out"):
        asyncio.run(openai_reply(b"\0\0" * 1600, connector=connector))


@pytest.mark.parametrize("error, expected", [
    ({"code": "model_not_found", "message": "SECRET transcript"}, "model_not_found"),
    ({"code": "insufficient_quota", "message": "SECRET key"}, "insufficient_quota"),
    ({"code": "invalid_value", "param": "session.audio.output.voice", "message": "SECRET"},
     "field=session.audio.output.voice"),
    ({"code": "SECRET", "param": "SECRET", "message": "SECRET"}, "unclassified"),
])
def test_provider_error_is_actionable_without_logging_raw_fields(monkeypatch, error, expected):
    monkeypatch.setenv("OPENAI_API_KEY", "sk-unit-test-placeholder")
    socket = FakeSocket([{"type": "error", "error": error}])
    with pytest.raises(VoiceError, match=expected) as exc:
        asyncio.run(openai_reply(b"\0\0" * 1600, connector=lambda *a, **k: socket))
    assert "SECRET" not in str(exc.value)


def test_failed_response_preserves_safe_quota_reason(monkeypatch):
    monkeypatch.setenv("OPENAI_API_KEY", "sk-unit-test-placeholder")
    socket = FakeSocket([
        {"type": "session.created"}, {"type": "session.updated"},
        {"type": "response.done", "response": {"status": "failed", "status_details": {
            "error": {"code": "insufficient_quota", "message": "SECRET"}}}},
    ])
    with pytest.raises(VoiceError, match="insufficient_quota") as exc:
        asyncio.run(openai_reply(b"\0\0" * 1600, connector=lambda *a, **k: socket))
    assert "SECRET" not in str(exc.value)


def test_handshake_http_status_is_preserved_without_response_body(monkeypatch):
    monkeypatch.setenv("OPENAI_API_KEY", "sk-unit-test-placeholder")

    def connector(*args, **kwargs):
        raise InvalidStatus(SimpleNamespace(status_code=401, body=b"SECRET"))

    with pytest.raises(VoiceError, match="handshake HTTP 401") as exc:
        asyncio.run(openai_reply(b"\0\0" * 1600, connector=connector))
    assert "SECRET" not in str(exc.value)


def test_voice_route_returns_variable_length_reply_and_requires_https():
    async def fake(pcm):
        assert len(pcm) == 64000
        return b"\0\0" * 120000

    with TestClient(create_app(TOKEN, voice_provider=fake), base_url="https://testserver") as client:
        response = client.post("/audio/assistant", headers=HEADERS, content=b"\0" * 64000)
        assert response.status_code == 200
        assert len(response.content) == 240000  # Reply length is independent of recording length
        assert response.headers["x-audio-format"] == "pcm_s16le_24000_mono"
        assert response.headers["cache-control"] == "no-store"
        assert client.post("/audio/assistant", content=b"\0" * 3200).status_code == 401
        assert client.post("/audio/assistant", headers=HEADERS, content=b"\0\0").status_code == 422
    with TestClient(create_app(TOKEN, voice_provider=fake)) as client:
        assert client.post("/audio/assistant", headers=HEADERS, content=b"\0" * 3200).status_code == 426


def test_voice_route_errors_do_not_expose_provider_secrets():
    async def fake(pcm):
        raise RuntimeError("SECRET-KEY and private transcript")

    with TestClient(create_app(TOKEN, voice_provider=fake), base_url="https://testserver") as client:
        response = client.post("/audio/assistant", headers=HEADERS, content=b"\0" * 3200)
        assert response.status_code == 502
        assert "SECRET" not in response.text


def test_voice_route_rejects_concurrent_requests_without_second_cloud_call():
    async def scenario():
        entered, release = asyncio.Event(), asyncio.Event()

        async def fake(pcm):
            entered.set()
            await release.wait()
            return b"\0\0"

        transport = httpx.ASGITransport(app=create_app(TOKEN, voice_provider=fake))
        async with httpx.AsyncClient(transport=transport, base_url="https://testserver") as client:
            first = asyncio.create_task(client.post("/audio/assistant", headers=HEADERS, content=b"\0" * 3200))
            await entered.wait()
            second = await client.post("/audio/assistant", headers=HEADERS, content=b"\0" * 3200)
            assert second.status_code == 429
            release.set()
            assert (await first).status_code == 200

    asyncio.run(scenario())


def test_private_config_does_not_override_explicit_environment(tmp_path):
    path = tmp_path / ".openai.json"
    path.write_text(json.dumps({"OPENAI_API_KEY": "sk-file-placeholder", "DESK_OPENAI_MODEL": "example"}))
    env = load_openai_config(path, {"OPENAI_API_KEY": "sk-env-placeholder"})
    assert env == {"OPENAI_API_KEY": "sk-env-placeholder", "DESK_OPENAI_MODEL": "example"}


def test_ai_pairing_and_echo_rollback_preserve_hardware_settings(tmp_path):
    config = tmp_path / "sdkconfig"
    config.write_text('CONFIG_DESK_WIFI_SSID="TestNet"\nCONFIG_DESK_AUDIO_VOLUME=75\n'
                      'CONFIG_DESK_AUDIO_MIC_CHANNEL=1\nCONFIG_DESK_AUDIO_ECHO_ENABLE=y\n')
    token = tmp_path / "token"
    token.write_text("unit-test-pairing-token-for-ai-mode-1234\n")
    cert = setup(tmp_path / "tls", "127.0.0.1")
    with pytest.raises(ValueError, match="requires --tls"):
        configure(config, token, "127.0.0.1", assistant=True)
    configure(config, token, "127.0.0.1", tls=True, assistant=True, certificate=cert)
    result = config.read_text()
    assert 'CONFIG_DESK_WIFI_SSID="TestNet"' in result
    assert "CONFIG_DESK_AUDIO_VOLUME=75" in result
    assert "CONFIG_DESK_AUDIO_MIC_CHANNEL=1" in result
    assert "CONFIG_DESK_AUDIO_ASSISTANT_ENABLE=y" in result
    assert "# CONFIG_DESK_AUDIO_ECHO_ENABLE is not set" in result
    assert '"https://127.0.0.1:8443/audio/assistant"' in result
    assert '"https://127.0.0.1:8443/alarms"' in result
    assert '"https://127.0.0.1:8443/actuators"' in result
    configure(config, token, "127.0.0.1", tls=True, audio_echo=True, certificate=cert)
    result = config.read_text()
    assert "CONFIG_DESK_AUDIO_ECHO_ENABLE=y" in result
    assert "# CONFIG_DESK_AUDIO_ASSISTANT_ENABLE is not set" in result
