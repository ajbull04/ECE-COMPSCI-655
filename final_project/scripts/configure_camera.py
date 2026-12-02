"""Enable native camera snapshots first, then optional built-in head motion."""
import argparse
import os
from pathlib import Path
import re

ROOT = Path(__file__).resolve().parents[1]


def configure(path, *, motion=False, mirror=0, flip=0, enabled=True):
    text = path.read_text()
    if "CONFIG_DESK_AUDIO_ASSISTANT_ENABLE=y" not in text.splitlines():
        raise ValueError("Pair with --tls --assistant before enabling the camera")
    if mirror not in (0, 1) or flip not in (0, 1):
        raise ValueError("Mirror and flip must be 0 or 1")
    settings = {
        "CONFIG_DESK_CAMERA_ENABLE": "y" if enabled else "n", "CONFIG_DESK_HEAD_ENABLE": "y" if enabled and motion else "n",
        "CONFIG_DESK_CAMERA_MIRROR": str(mirror), "CONFIG_DESK_CAMERA_FLIP": str(flip),
        "CONFIG_SPIRAM": "y" if enabled else "n", "CONFIG_SPIRAM_MODE_QUAD": "y", "CONFIG_SPIRAM_MODE_OCT": "n",
        "CONFIG_SPIRAM_SPEED_40M": "y", "CONFIG_SPIRAM_SPEED_80M": "n",
        "CONFIG_SPIRAM_USE_MALLOC": "y", "CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL": "512",
        "CONFIG_SPIRAM_MALLOC_RESERVE_INTERNAL": "65536",
        "CONFIG_GC0308_SUPPORT": "y", "CONFIG_CAMERA_PSRAM_DMA": "n",
        "CONFIG_SCCB_HARDWARE_I2C_DRIVER_NEW": "y", "CONFIG_SCCB_HARDWARE_I2C_DRIVER_LEGACY": "n",
        "CONFIG_CAMERA_DMA_BUFFER_SIZE_MAX": "16384",
    }
    # Keep only the actual sensor to limit flash size. Drivers remain upstream code.
    kconfig = (ROOT / "firmware/components/esp32-camera/Kconfig").read_text()
    for key in re.findall(r"config ([A-Z0-9_]+_SUPPORT)\b", kconfig):
        if key != "GC0308_SUPPORT":
            settings["CONFIG_" + key] = "n"
    lines = []
    for line in text.splitlines():
        key = line[2:].split(" ")[0] if line.startswith("# CONFIG_") else line.split("=", 1)[0]
        if key not in settings:
            lines.append(line)
    lines.extend(f"# {key} is not set" if value == "n" else f"{key}={value}" for key, value in settings.items())
    temporary = path.with_suffix(".camera.tmp")
    fd = os.open(temporary, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
    os.chmod(temporary, 0o600)
    with os.fdopen(fd, "w") as stream:
        stream.write("\n".join(lines) + "\n")
    os.replace(temporary, path)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--snapshots", action="store_true")
    mode.add_argument("--motion", action="store_true")
    mode.add_argument("--disable", action="store_true", help="Return to voice/timers without camera PSRAM")
    parser.add_argument("--mirror", type=int, choices=[0, 1], default=0)
    parser.add_argument("--flip", type=int, choices=[0, 1], default=0)
    args = parser.parse_args()
    try:
        configure(ROOT / "firmware/sdkconfig", motion=args.motion, mirror=args.mirror, flip=args.flip, enabled=not args.disable)
    except (OSError, ValueError) as exc:
        raise SystemExit(f"Camera configuration failed: {exc}")
    print("Camera mode configured. Existing voice, lamp, and Wi-Fi settings retained.")
    print("Camera/head/PSRAM disabled after flash." if args.disable else
          "Head motion enabled after flash; clear the head's path first." if args.motion else
          "Snapshot mode selected; built-in head motors remain disabled.")
