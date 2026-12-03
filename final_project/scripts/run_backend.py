"""Start the Pi backend with a persistent, owner-readable pairing token."""
import argparse
import os
from pathlib import Path
import secrets
import sys


ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
from scripts.configure_openai import load_openai_config


def load_or_create_token(path):
    try:
        fd = os.open(path, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
    except FileExistsError:
        pass
    else:
        with os.fdopen(fd, "w") as stream:
            stream.write(secrets.token_urlsafe(32) + "\n")
    os.chmod(path, 0o600)
    token = path.read_text().strip()
    if not 24 <= len(token) <= 128 or any(not (c.isascii() and (c.isalnum() or c in "_-")) for c in token):
        raise ValueError("Invalid pairing token file; expected 24-128 URL-safe ASCII characters")
    return token


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--host", default="0.0.0.0")
    parser.add_argument("--port", type=int)
    parser.add_argument("--tls", action="store_true", help="Use .tls identity and default to port 8443")
    args = parser.parse_args()
    token = load_or_create_token(ROOT / ".device-token")
    env = dict(os.environ, DESK_DEVICE_TOKEN=token)
    load_openai_config(ROOT / ".openai.json", env)
    print("Using persistent pairing token in .device-token (token is not logged)", flush=True)
    os.chdir(ROOT)
    command = [sys.executable, "-m", "uvicorn", "backend.app:app",
               "--host", args.host, "--port", str(args.port or (8443 if args.tls else 8000)),
               "--workers", "1", "--timeout-graceful-shutdown", "10"]
    if args.tls:
        cert, key = ROOT / ".tls/server.crt", ROOT / ".tls/server.key"
        if not cert.is_file() or not key.is_file():
            raise SystemExit("Run scripts/setup_tls.py --host YOUR_PI_IP first.")
        command += ["--ssl-certfile", str(cert), "--ssl-keyfile", str(key)]
    os.execve(sys.executable, command, env)


if __name__ == "__main__":
    main()
