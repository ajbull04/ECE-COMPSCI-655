"""Copy a Pi pairing token into local firmware config without printing it."""
import argparse
import ipaddress
import json
import os
import ssl
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def configure(config_path, token_path, host, *, tls=False, audio_echo=False, assistant=False, certificate=None):
    address = ipaddress.IPv4Address(host)
    token = token_path.read_text().strip()
    if not 24 <= len(token) <= 128 or any(not (c.isascii() and (c.isalnum() or c in "_-")) for c in token):
        raise ValueError("Pairing token must be 24-128 URL-safe ASCII characters")
    settings = {
        "CONFIG_DESK_UI_ENABLE": "y",
        "CONFIG_DESK_DEVICE_LINK_ENABLE": "y",
        "CONFIG_DESK_DEVICE_ID": json.dumps("stackchan-01"),
        "CONFIG_DESK_DEVICE_TOKEN": json.dumps(token),
        "CONFIG_DESK_PI_WEBSOCKET_URL": json.dumps(f"ws://{address}:8000/device"),
        "CONFIG_DESK_PI_HEALTH_URL": json.dumps(f"http://{address}:8000/health"),
        "CONFIG_PARTITION_TABLE_SINGLE_APP": "n",
        "CONFIG_PARTITION_TABLE_SINGLE_APP_LARGE": "y",
        "CONFIG_WS_TRANSPORT": "y",
    }
    if audio_echo and assistant:
        raise ValueError("Choose either audio echo or assistant mode")
    if (audio_echo or assistant) and not tls:
        raise ValueError("Audio pairing requires --tls")
    if tls:
        if certificate is None:
            raise ValueError("Provide the Pi's public TLS certificate")
        certificate = certificate.resolve()
        ssl.create_default_context(cafile=str(certificate))
        settings.update({
            "CONFIG_DESK_TLS_ENABLE": "y",
            "CONFIG_DESK_TLS_CERT_FILE": json.dumps(str(certificate)),
            "CONFIG_DESK_TLS_BOOTSTRAP_EPOCH": json.dumps(str(int(time.time()))),
            "CONFIG_DESK_PI_WEBSOCKET_URL": json.dumps(f"wss://{address}:8443/device"),
            "CONFIG_DESK_PI_HEALTH_URL": json.dumps(f"https://{address}:8443/health"),
            "CONFIG_ESP_MAIN_TASK_STACK_SIZE": "8192",
        })
    else:
        settings["CONFIG_DESK_TLS_ENABLE"] = "n"
    settings["CONFIG_DESK_AUDIO_ECHO_ENABLE"] = "y" if audio_echo else "n"
    settings["CONFIG_DESK_AUDIO_ASSISTANT_ENABLE"] = "y" if assistant else "n"
    if assistant:
        settings["CONFIG_DESK_AUDIO_TEST_ENABLE"] = "y"
        settings["CONFIG_DESK_PI_AUDIO_ASSISTANT_URL"] = json.dumps(f"https://{address}:8443/audio/assistant")
        settings["CONFIG_DESK_PI_ALARMS_URL"] = json.dumps(f"https://{address}:8443/alarms")
        settings["CONFIG_DESK_PI_ACTUATORS_URL"] = json.dumps(f"https://{address}:8443/actuators")
        settings["CONFIG_DESK_PI_CAMERA_URL"] = json.dumps(f"https://{address}:8443/camera")
        settings["CONFIG_DESK_PI_COMPANION_URL"] = json.dumps(f"https://{address}:8443/companion")
    if audio_echo:
        settings["CONFIG_DESK_AUDIO_TEST_ENABLE"] = "y"
        settings["CONFIG_DESK_PI_AUDIO_ECHO_URL"] = json.dumps(f"https://{address}:8443/audio/echo")
    lines = config_path.read_text().splitlines()
    result = []
    for line in lines:
        key = line[2:].split(" ")[0] if line.startswith("# CONFIG_") else line.split("=", 1)[0]
        if key not in settings:
            result.append(line)
    for key, value in settings.items():
        result.append(f"# {key} is not set" if value == "n" else f"{key}={value}")
    temporary = config_path.with_suffix(".pairing.tmp")
    fd = os.open(temporary, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
    with os.fdopen(fd, "w") as stream:
        stream.write("\n".join(result) + "\n")
    os.chmod(temporary, 0o600)
    os.replace(temporary, config_path)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--host", default="172.28.103.33")
    parser.add_argument("--token-file", type=Path, default=ROOT / ".device-token")
    parser.add_argument("--tls", action="store_true")
    parser.add_argument("--audio-echo", action="store_true")
    parser.add_argument("--assistant", action="store_true", help="Use Pi/OpenAI voice replies")
    parser.add_argument("--certificate", type=Path, default=ROOT / "firmware/main/pi-server-cert.pem")
    args = parser.parse_args()
    try:
        configure(ROOT / "firmware/sdkconfig", args.token_file, args.host,
                  tls=args.tls, audio_echo=args.audio_echo, assistant=args.assistant, certificate=args.certificate)
    except (OSError, ValueError, ssl.SSLError) as exc:
        raise SystemExit(f"Pairing failed: {exc}")
    print("Pairing configured; existing Wi-Fi settings retained. Token is not printed.")
    print("Larger app partition selected. Build and flash from firmware/.")
    if args.assistant:
        print("OpenAI voice mode enabled. Configure the API key on the Pi, then rebuild and flash.")
    if args.audio_echo:
        print("Verified HTTPS audio echo enabled. The public certificate is embedded; private key stays on Pi.")
