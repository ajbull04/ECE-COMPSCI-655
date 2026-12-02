"""Send an authenticated local light/servo test to the running Pi; no OpenAI call."""
import argparse
import ipaddress
import json
from pathlib import Path
import ssl
from urllib.error import HTTPError, URLError
from urllib.request import Request, urlopen

ROOT = Path(__file__).resolve().parents[1]


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", default="172.28.103.33")
    sub = parser.add_subparsers(dest="command", required=True)
    sub.add_parser("test").add_argument("angle", type=int)
    sub.add_parser("on")
    sub.add_parser("off")
    args = parser.parse_args()
    try:
        host = ipaddress.IPv4Address(args.host)
        token = (ROOT / ".device-token").read_text().strip()
        if not 24 <= len(token) <= 128 or any(not (c.isascii() and (c.isalnum() or c in "_-")) for c in token):
            raise ValueError("Invalid local device token")
        context = ssl.create_default_context(cafile=str(ROOT / ".tls/server.crt"))
        path = "servo-test" if args.command == "test" else "light"
        payload = {"angle": args.angle} if args.command == "test" else {"state": args.command}
        request = Request(f"https://{host}:8443/actuators/{path}", data=json.dumps(payload).encode(), headers={
            "Authorization": f"Bearer {token}", "Content-Type": "application/json",
        })
        with urlopen(request, context=context, timeout=25) as response:
            result = json.loads(response.read(4096))
    except HTTPError as exc:
        raise SystemExit(f"Pi returned HTTP {exc.code}; check backend logs")
    except (URLError, ValueError, OSError) as exc:
        raise SystemExit(f"Local light request failed ({type(exc).__name__}); check Pi address, TLS certificate, and server")
    print(json.dumps(result, indent=2))
    raise SystemExit(0 if result.get("ok") else 1)
