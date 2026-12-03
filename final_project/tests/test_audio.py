from fastapi.testclient import TestClient
from backend.app import create_app
from backend.audio import MAX_AUDIO_BYTES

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
        assert client.post("/audio/echo", headers=HEADERS, content=b"a" * (MAX_AUDIO_BYTES+2)).status_code == 413
        wrong = dict(HEADERS, **{"X-Audio-Format": "mp3"})
        assert client.post("/audio/echo", headers=wrong, content=b"\0\0").status_code == 422


def test_ten_second_clip_is_accepted_and_exact_audio_reaches_provider():
    received=[]
    async def provider(pcm):
        received.append(pcm)
        return b'\0\0'*100
    # Distinct tail proves the task-description end isn't truncated by the route.
    pcm=b'\0\0'*(MAX_AUDIO_BYTES//2-1)+b'\x34\x12'
    with TestClient(create_app(TOKEN,voice_provider=provider),base_url='https://testserver') as client:
        response=client.post('/audio/assistant',headers=HEADERS,content=pcm)
        assert response.status_code==200 and received==[pcm]
        assert client.post('/audio/assistant',headers=HEADERS,content=pcm+b'\0\0').status_code==413
        assert len(received)==1
        assert client.post('/audio/echo',headers=HEADERS,content=pcm).content==pcm
