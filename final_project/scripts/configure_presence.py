"""Enable local Unit PIR arrival wake on StackChan PORT.C white/GPIO18."""
import argparse
import os
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def configure(path, *, enabled=True, warmup=30, cooldown=30, idle=120):
    for name, value, minimum, maximum in (("warmup", warmup, 10, 120),
            ("cooldown", cooldown, 5, 600), ("idle", idle, 10, 3600)):
        if type(value) is not int or not minimum <= value <= maximum:
            raise ValueError(f"{name} must be a whole number from {minimum} to {maximum} seconds")
    text = path.read_text()
    if enabled and "CONFIG_DESK_AUDIO_ASSISTANT_ENABLE=y" not in text.splitlines():
        raise ValueError("Pair with --tls --assistant before enabling presence")
    settings = {"CONFIG_DESK_PRESENCE_ENABLE": "y" if enabled else "n",
                "CONFIG_DESK_PRESENCE_WARMUP_SECONDS": str(warmup),
                "CONFIG_DESK_PRESENCE_COOLDOWN_SECONDS": str(cooldown),
                "CONFIG_DESK_PRESENCE_IDLE_SECONDS": str(idle)}
    lines = []
    for line in text.splitlines():
        key = line[2:].split(" ")[0] if line.startswith("# CONFIG_") else line.split("=", 1)[0]
        if key not in settings:
            lines.append(line)
    lines.extend(f"# {key} is not set" if value == "n" else f"{key}={value}"
                 for key, value in settings.items())
    temporary = path.with_suffix(".presence.tmp")
    fd = os.open(temporary, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
    os.chmod(temporary, 0o600)
    with os.fdopen(fd, "w") as stream:
        stream.write("\n".join(lines) + "\n")
    os.replace(temporary, path)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--enable", action="store_true")
    mode.add_argument("--disable", action="store_true")
    parser.add_argument("--warmup-seconds", type=int, default=30)
    parser.add_argument("--cooldown-seconds", type=int, default=30)
    parser.add_argument("--idle-seconds", type=int, default=120)
    args = parser.parse_args()
    try:
        configure(ROOT / "firmware/sdkconfig", enabled=not args.disable,
                  warmup=args.warmup_seconds, cooldown=args.cooldown_seconds, idle=args.idle_seconds)
    except (OSError, ValueError) as exc:
        raise SystemExit(f"Presence configuration failed: {exc}")
    print("Presence wake configured; voice, camera, servo, Wi-Fi and pairing settings retained.")
    print("Build and flash. Microphone remains push-to-talk; no automatic cloud requests.")
