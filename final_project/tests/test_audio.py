from fastapi.testclient import TestClient
from backend.app import create_app

TOKEN = "test-only-device-token-123456789"
HEADERS = {"Authorization": f"Bearer {TOKEN}", "Content-Type": "application/octet-stream",
           "X-Audio-Format": "pcm_s16le_16000_mono"}


def test_audio_echo_returns_identical_pcm_without_saving(tmp_path):
    with TestClient(create_app(TOKEN), base_url="https://testserver") as client:
        pcm = b"\x00\x00\xff\x7f\x00\x80" * 100
        response = client.post("/audio/echo", headers=HEADERS, content=pcm)
        assert response.status_code == 200
        assert response.content == pcm
        assert response.headers["cache-control"] == "no-store"


def test_audio_requires_auth_and_tls():
    with TestClient(create_app(TOKEN)) as client:
        assert client.post("/audio/echo", content=b"\0\0").status_code == 401
        assert client.post("/audio/echo", headers=HEADERS, content=b"\0\0").status_code == 426


def test_audio_rejects_wrong_format_and_bad_sample_lengths():
    with TestClient(create_app(TOKEN), base_url="https://testserver") as client:
        assert client.post("/audio/echo", headers=HEADERS, content=b"a").status_code == 422
        assert client.post("/audio/echo", headers=HEADERS, content=b"").status_code == 422
        assert client.post("/audio/echo", headers=HEADERS, content=b"a" * 64002).status_code == 413
        wrong = dict(HEADERS, **{"X-Audio-Format": "mp3"})
        assert client.post("/audio/echo", headers=wrong, content=b"\0\0").status_code == 422
