"""Enable StackChan companion cues; head gestures require an explicit opt-in."""
import argparse
import json
import os
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def configure(path, *, enabled=True, gestures=False, nfc=False):
    text = path.read_text()
    values = dict(line.split("=", 1) for line in text.splitlines() if line.startswith("CONFIG_") and "=" in line)
    if enabled and values.get("CONFIG_DESK_AUDIO_ASSISTANT_ENABLE") != "y":
        raise ValueError("Pair with --tls --assistant first")
    if gestures and values.get("CONFIG_DESK_HEAD_ENABLE") != "y":
        raise ValueError("Enable and test camera head motion before permitting companion gestures")
    base = json.loads(values.get("CONFIG_DESK_PI_ACTUATORS_URL", '"https://172.28.103.33:8443/actuators"'))
    if not base.startswith("https://") or not base.endswith("/actuators"):
        raise ValueError("Expected an HTTPS actuators base URL")
    settings = {"CONFIG_DESK_COMPANION_ENABLE": "y" if enabled else "n",
        "CONFIG_DESK_COMPANION_GESTURES_ENABLE": "y" if enabled and gestures else "n",
        "CONFIG_DESK_COMPANION_NFC_ENABLE": "y" if enabled and nfc else "n",
        "CONFIG_DESK_PI_COMPANION_URL": json.dumps(base.removesuffix("/actuators") + "/companion")}
    lines = []
    for line in text.splitlines():
        key = line[2:].split(" ")[0] if line.startswith("# CONFIG_") else line.split("=", 1)[0]
        if key not in settings:
            lines.append(line)
    lines.extend(f"# {k} is not set" if v == "n" else f"{k}={v}" for k, v in settings.items())
    temporary = path.with_suffix(".companion.tmp")
    fd = os.open(temporary, os.O_CREAT | os.O_TRUNC | os.O_WRONLY, 0o600)
    os.chmod(temporary, 0o600)
    with os.fdopen(fd, "w") as stream:
        stream.write("\n".join(lines) + "\n")
    os.replace(temporary, path)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    group = parser.add_mutually_exclusive_group(required=True)
    group.add_argument("--enable", action="store_true")
    group.add_argument("--disable", action="store_true")
    parser.add_argument("--gestures", action="store_true")
    parser.add_argument("--nfc", action="store_true")
    args = parser.parse_args()
    try:
        configure(ROOT / "firmware/sdkconfig", enabled=not args.disable, gestures=args.gestures, nfc=args.nfc)
    except (OSError, ValueError) as exc:
        raise SystemExit(f"Companion configuration failed: {exc}")
    print("Companion configured; existing voice, Wi-Fi, lamp, head and presence settings retained.")
    print("Head gestures also require the Pi movement setting. Build and flash to apply.")
