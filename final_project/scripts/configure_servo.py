"""Configure PORT.B GPIO9 servo testing or explicit measured switch positions."""
import argparse
import os
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def configure(path, *, calibrated=False, direct=False, minimum=None, maximum=None, rest=None, on=None, off=None):
    text = path.read_text()
    values = dict(line.split("=", 1) for line in text.splitlines() if line.startswith("CONFIG_") and "=" in line)
    if values.get("CONFIG_DESK_AUDIO_ASSISTANT_ENABLE") != "y":
        raise ValueError("Run pair_stackchan.py --tls --assistant first")
    if calibrated and any(angle is None for angle in ((on, off) if direct else (rest, on, off))):
        raise ValueError("Calibrated mode requires explicit --on-angle and --off-angle, plus --rest-angle unless --direct is used")
    keys = {"MIN": (minimum, 60), "MAX": (maximum, 120), "REST": (rest, 90),
            "ON": (on, 80), "OFF": (off, 100)}
    angles = {name: supplied if supplied is not None else int(values.get(f"CONFIG_DESK_LAMP_{name}_ANGLE", default))
              for name, (supplied, default) in keys.items()}
    if not 0 <= angles["MIN"] < angles["MAX"] <= 180:
        raise ValueError("Require 0 <= minimum < maximum <= 180")
    if any(not angles["MIN"] <= angles[name] <= angles["MAX"] for name in (("ON", "OFF") if direct else ("REST", "ON", "OFF"))):
        raise ValueError("Rest, on, and off positions must be inside the configured bounds")
    if calibrated and len({angles[name] for name in (("ON", "OFF") if direct else ("REST", "ON", "OFF"))}) != (2 if direct else 3):
        raise ValueError("Calibrated active positions must differ")
    settings = {f"CONFIG_DESK_LAMP_{name}_ANGLE": str(value) for name, value in angles.items()}
    settings["CONFIG_DESK_LAMP_DIRECT"] = "y" if direct else "n"
    settings["CONFIG_DESK_LAMP_SERVO_ENABLE"] = "y"
    settings["CONFIG_DESK_LAMP_CALIBRATED"] = "y" if calibrated else "n"
    lines = []
    for line in text.splitlines():
        key = line[2:].split(" ")[0] if line.startswith("# CONFIG_") else line.split("=", 1)[0]
        if key not in settings:
            lines.append(line)
    lines.extend(f"# {key} is not set" if value == "n" else f"{key}={value}" for key, value in settings.items())
    temporary = path.with_suffix(".servo.tmp")
    fd = os.open(temporary, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
    os.chmod(temporary, 0o600)
    with os.fdopen(fd, "w") as stream:
        stream.write("\n".join(lines) + "\n")
    os.replace(temporary, path)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--test", action="store_true", help="Allow bounded manual tests; voice light control remains disabled")
    mode.add_argument("--calibrated", action="store_true", help="Use physically measured positions for voice control")
    parser.add_argument("--direct", action="store_true", help="Move directly to ON/OFF; no neutral/rest movement")
    parser.add_argument("--min-angle", type=int)
    parser.add_argument("--max-angle", type=int)
    parser.add_argument("--rest-angle", type=int)
    parser.add_argument("--on-angle", type=int)
    parser.add_argument("--off-angle", type=int)
    args = parser.parse_args()
    try:
        configure(ROOT / "firmware/sdkconfig", calibrated=args.calibrated, direct=args.direct, minimum=args.min_angle,
                  maximum=args.max_angle, rest=args.rest_angle, on=args.on_angle, off=args.off_angle)
    except (ValueError, OSError) as exc:
        raise SystemExit(f"Servo configuration failed: {exc}")
    print("Configured external PORT.B GPIO9 servo; no movement or flashing performed.")
    print("Voice light control enabled after flash." if args.calibrated else
          "Test mode selected. Voice light control remains blocked until calibration.")
