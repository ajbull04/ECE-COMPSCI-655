"""Exercise a real TLS socket and PCM echo using temporary test credentials."""
import os
from pathlib import Path
import secrets
import socket
import ssl
import subprocess
import sys
import tempfile
import time
from urllib.error import HTTPError, URLError
from urllib.request import Request, urlopen

from setup_tls import setup

ROOT = Path(__file__).resolve().parents[1]


def main():
    with tempfile.TemporaryDirectory(prefix="desk-https-check-") as directory:
        directory = Path(directory)
        cert = setup(directory / "identity", "127.0.0.1")
        wrong_cert = setup(directory / "wrong-identity", "127.0.0.1")
        trusted = ssl.create_default_context(cafile=str(cert))
        wrong_trust = ssl.create_default_context(cafile=str(wrong_cert))
        token = secrets.token_urlsafe(32)
        with socket.socket() as listener:
            listener.bind(("127.0.0.1", 0))
            port = listener.getsockname()[1]
        server = subprocess.Popen([
            sys.executable, "-m", "uvicorn", "backend.app:app", "--host", "127.0.0.1",
            "--port", str(port), "--ssl-certfile", str(cert),
            "--ssl-keyfile", str(directory / "identity/server.key"), "--log-level", "warning",
        ], cwd=ROOT, env=dict(os.environ, DESK_DEVICE_TOKEN=token))
        try:
            health = f"https://127.0.0.1:{port}/health"
            for _ in range(100):
                if server.poll() is not None:
                    raise RuntimeError("TLS server exited during startup")
                try:
                    with urlopen(health, context=trusted, timeout=.3) as response:
                        assert response.status == 200
                    break
                except URLError:
                    time.sleep(.05)
            else:
                raise RuntimeError("TLS server did not become ready")
            pcm = bytes(range(256)) * 250  # full 64 KB boundary clip
            request = Request(f"https://127.0.0.1:{port}/audio/echo", data=pcm, headers={
                "Authorization": f"Bearer {token}", "Content-Type": "application/octet-stream",
                "X-Audio-Format": "pcm_s16le_16000_mono",
            })
            with urlopen(request, context=trusted, timeout=5) as response:
                assert response.read() == pcm
            print("PASS: verified HTTPS health and identical 64000-byte audio echo")
            for url, context, label in [
                (health, wrong_trust, "wrong certificate"),
                (f"https://localhost:{port}/health", trusted, "wrong hostname"),
            ]:
                try:
                    urlopen(url, context=context, timeout=2)
                except URLError as error:
                    assert isinstance(error.reason, ssl.SSLCertVerificationError), error
                else:
                    raise AssertionError(f"TLS accepted {label}")
                print(f"PASS: rejected {label}")
            unauthenticated = Request(f"https://127.0.0.1:{port}/audio/echo", data=b"\0\0")
            try:
                urlopen(unauthenticated, context=trusted, timeout=2)
            except HTTPError as error:
                assert error.code == 401
            else:
                raise AssertionError("Unauthenticated audio was accepted")
            print("PASS: rejected unauthenticated audio")
        finally:
            server.terminate()
            try:
                server.wait(timeout=5)
            except subprocess.TimeoutExpired:
                server.kill()
                server.wait()


if __name__ == "__main__":
    main()
