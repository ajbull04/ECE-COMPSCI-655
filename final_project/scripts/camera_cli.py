"""Pi camera checks. Snapshot/move are local; look/find also use cloud AI."""
import argparse
import ipaddress
import json
import os
from pathlib import Path
import ssl
from urllib.error import HTTPError, URLError
from urllib.request import Request, urlopen

ROOT = Path(__file__).resolve().parents[1]


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", default="172.28.103.33")
    sub = parser.add_subparsers(dest="command", required=True)
    sub.add_parser("snapshot").add_argument("--output", type=Path, default=ROOT / ".state/camera-test.jpg")
    move = sub.add_parser("move")
    move.add_argument("yaw", type=int)
    move.add_argument("pitch", type=int)
    sub.add_parser("look").add_argument("question", nargs="?", default="Describe what is visible.")
    find = sub.add_parser("find")
    find.add_argument("--wide", action="store_true")
    find.add_argument("--center", action="store_true")
    args = parser.parse_args()
    payload = {"yaw": args.yaw, "pitch": args.pitch} if args.command == "move" else (
        {"question": args.question} if args.command == "look" else {})
    if args.command == "find":
        payload = {"wide": args.wide, "center": args.center}
    path = "find-person" if args.command == "find" else args.command
    try:
        host = ipaddress.IPv4Address(args.host)
        token = (ROOT / ".device-token").read_text().strip()
        if not 24 <= len(token) <= 128 or any(not (c.isascii() and (c.isalnum() or c in "_-")) for c in token):
            raise ValueError("Invalid local pairing token")
        context = ssl.create_default_context(cafile=str(ROOT / ".tls/server.crt"))
        request = Request(f"https://{host}:8443/camera/{path}", data=json.dumps(payload).encode(), headers={
            "Authorization": f"Bearer {token}", "Content-Type": "application/json"})
        with urlopen(request, context=context, timeout=140) as response:
            body = response.read(262144)
            if args.command == "snapshot":
                if response.headers.get_content_type() != "image/jpeg" or not body.startswith(b"\xff\xd8"):
                    raise ValueError("Pi returned no JPEG")
                args.output.parent.mkdir(parents=True, exist_ok=True, mode=0o700)
                fd = os.open(args.output, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
                os.chmod(args.output, 0o600)
                with os.fdopen(fd, "wb") as stream:
                    stream.write(body)
                print(f"Saved requested snapshot to {args.output}; no cloud request made")
            else:
                result = json.loads(body)
                print(json.dumps(result, indent=2))
                raise SystemExit(0 if result.get("ok") else 1)
    except HTTPError as exc:
        raise SystemExit(f"Pi returned HTTP {exc.code}; check backend and robot logs")
    except (URLError, ValueError, OSError) as exc:
        raise SystemExit(f"Camera request failed ({type(exc).__name__}); check Pi connection and logs")
