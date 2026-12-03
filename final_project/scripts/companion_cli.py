"""Configure/test the live Pi companion policy over verified HTTPS."""
import argparse
import ipaddress
import json
from pathlib import Path
import ssl
from urllib.error import HTTPError, URLError
from urllib.request import Request, urlopen

ROOT = Path(__file__).resolve().parents[1]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", default="172.28.103.33")
    sub = parser.add_subparsers(dest="command", required=True)
    sub.add_parser("status")
    sub.add_parser("preset").add_argument("name", choices=["quiet", "companion", "chatty"])
    sub.add_parser("activity").add_argument("level", choices=["normal", "lively", "demo"])
    sub.add_parser("cue").add_argument("expression", choices=["curious", "focused", "confused", "delighted", "playful"])
    sub.add_parser("focus").add_argument("seconds", type=int)
    for name in ("finish-focus", "cancel-focus", "dismiss", "check-focus"):
        sub.add_parser(name)
    settings = sub.add_parser("settings")
    for key in ("playfulness", "talkativeness"):
        settings.add_argument("--" + key, type=float)
    for key in ("movement", "leds", "idle-gestures", "quiet-hours", "wide-looks", "face-before-speech", "arrival-routine", "focus-phone-checks"):
        settings.add_argument("--" + key, choices=["on", "off"])
    for key in ("arrival-cooldown-seconds","focus-check-seconds","phone-warning-cooldown-seconds"):
        settings.add_argument("--"+key,type=int)
    settings.add_argument("--camera-yaw-sign", type=int, choices=[-1,1])
    settings.add_argument("--camera-pitch-sign", type=int, choices=[-1,1])
    settings.add_argument("--look-angle", type=int)
    settings.add_argument("--quiet-start", type=int)
    settings.add_argument("--quiet-end", type=int)
    settings.add_argument("--timezone")
    settings.add_argument("--nfc-action", choices=["curious", "toggle_focus"])
    settings.add_argument("--nfc-focus-seconds", type=int)
    settings.add_argument("--activity-level", choices=["normal", "lively", "demo"])
    args = parser.parse_args()
    host = ipaddress.IPv4Address(args.host)
    token = (ROOT / ".device-token").read_text().strip()
    if not 24 <= len(token) <= 128 or any(not (c.isascii() and (c.isalnum() or c in "_-")) for c in token):
        raise ValueError("Invalid local device token")
    context = ssl.create_default_context(cafile=str(ROOT / ".tls/server.crt"))

    def request(path, body=None, method=None):
        data = json.dumps(body).encode() if body is not None else None
        req = Request(f"https://{host}:8443/companion/{path}", data=data,
            method=method or ("POST" if body is not None else "GET"), headers={
                "Authorization": "Bearer " + token, "Content-Type": "application/json"})
        with urlopen(req, context=context, timeout=10) as response:
            return json.loads(response.read(16384))

    if args.command == "status":
        result = request("status")
    elif args.command == "preset":
        result = request("preset/" + args.name, {})
    elif args.command == "activity":
        result = request("activity/" + args.level, {})
    elif args.command == "cue":
        result = request("cue", {"expression": args.expression})
    elif args.command == "focus":
        result = request("focus", {"duration_seconds": args.seconds})
    elif args.command in ("finish-focus", "cancel-focus"):
        result = request("focus/" + ("finish" if args.command == "finish-focus" else "cancel"), {})
    elif args.command == "check-focus":
        result = request("check-focus", {})
    elif args.command == "dismiss":
        result = request("dismiss", {})
    else:
        body = request("status")["settings"]
        for key in body:
            value = getattr(args, key, None)
            if value is not None:
                body[key] = value == "on" if key in ("movement", "leds", "idle_gestures", "quiet_hours", "wide_looks", "face_before_speech", "arrival_routine", "focus_phone_checks") else value
        result = request("settings", body, "PUT")
    print(json.dumps(result, indent=2))
    return 0 if result.get("ok") else 1


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except HTTPError as exc:
        raise SystemExit(f"Pi returned HTTP {exc.code}; check companion arguments, backend version and logs")
    except (URLError, ValueError, OSError) as exc:
        raise SystemExit(f"Companion request failed ({type(exc).__name__}); check Pi address, certificate and server")
