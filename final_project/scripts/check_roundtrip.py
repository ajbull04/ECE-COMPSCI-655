"""Launch a temporary real server, exercise the simulator, and stop it."""
import os
from pathlib import Path
import secrets
import socket
import subprocess
import sys
import time
from urllib.request import urlopen


ROOT = Path(__file__).resolve().parents[1]


def main():
    env = dict(os.environ, DESK_DEVICE_TOKEN=secrets.token_urlsafe(32))
    with socket.socket() as listener:
        listener.bind(("127.0.0.1", 0))
        port = listener.getsockname()[1]
    server = subprocess.Popen(
        [sys.executable, "-m", "uvicorn", "backend.app:app", "--host", "127.0.0.1",
         "--port", str(port), "--log-level", "warning"], cwd=ROOT, env=env,
    )
    try:
        for _ in range(100):
            if server.poll() is not None:
                raise RuntimeError("Temporary backend exited during startup")
            try:
                with urlopen(f"http://127.0.0.1:{port}/health", timeout=.3) as response:
                    if response.status == 200:
                        break
            except OSError:
                time.sleep(.05)
        else:
            raise RuntimeError("Temporary backend did not become ready")
        subprocess.run(
            [sys.executable, "scripts/simulate_device.py", "--url", f"ws://127.0.0.1:{port}/device"],
            cwd=ROOT, env=env, check=True, timeout=15,
        )
    finally:
        server.terminate()
        try:
            server.wait(timeout=5)
        except subprocess.TimeoutExpired:
            server.kill()
            server.wait()


if __name__ == "__main__":
    main()
