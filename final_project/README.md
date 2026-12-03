# AI desk assistant

[Arrival routine, persistent task memory, and optional focus phone checks](docs/daily-assistant.md) are implemented in the Pi backend with offline integration tests; physical verification is pending.

StackChan is the physical interface, a Raspberry Pi runs the backend, and OpenAI provides voice responses. Device messaging, display/touch, microphone/speaker playback, encrypted Pi audio echo, and repeated cloud voice exchanges have passed on hardware. [MCP timer alarms](docs/timers.md) have also passed a physical test. [Desk-light servo control](docs/light-servo.md) has passed the mounted voice-control check, using OFF=60 and ON=180 degrees without a rest pose. [Camera input and requested person search](docs/camera-search.md) are implemented and build, ready for staged physical testing. [PIR arrival wake](docs/presence.md) has passed its local hardware test. Pi motion telemetry and the read-only MCP motion-status tool have also passed the hardware check. [Companion expressions, personality, focus sessions, and restrained initiative](docs/companion.md) are implemented and build; the staged hardware checks are next.

## 1. Prepare the Pi

Use [Raspberry Pi Imager](https://www.raspberrypi.com/software/) to write Raspberry Pi OS Lite (64-bit) to a microSD card. Select the actual Pi model in Imager. Set a username, password, hostname `desk-assistant`, enable SSH, and configure networking. Writing the image erases the selected storage device, so verify the target before writing.

Boot the Pi and connect from your laptop, replacing `YOUR_USERNAME`:

```sh
ssh YOUR_USERNAME@desk-assistant.local
```

If that hostname doesn't resolve, use the Pi's IP address. Campus networks can isolate devices; use a network that allows laptop-to-Pi and StackChan-to-Pi connections. StackChan requires 2.4 GHz Wi-Fi. Ethernet for the Pi is fine when it can communicate with the wireless devices.

Install Python tools on the Pi:

```sh
sudo apt update
sudo apt install -y python3-venv python3-pip
```

Copy this project directory from your laptop to the Pi. Run the following **on the laptop from this project's directory**, substituting your Pi username:

```sh
rsync -av --exclude='.venv' --exclude='__pycache__' --exclude='.pytest_cache' --exclude='.env' --exclude='.openai*' --exclude='.device-token' --exclude='.tls/' --exclude='.state/' --exclude='firmware/' ./ YOUR_USERNAME@desk-assistant.local:~/desk-assistant/
```

Do not copy the laptop's virtual environment to the Pi; create a fresh one there.

## 2. Start the backend

On the Pi (or on your laptop for development), enter the project directory:

```sh
cd ~/desk-assistant
python3 -m venv .venv
.venv/bin/python -m pip install -r requirements.txt
```

Generate a device token and keep this terminal open:

```sh
export DESK_DEVICE_TOKEN="$(.venv/bin/python -c 'import secrets; print(secrets.token_urlsafe(32))')"
.venv/bin/python -m uvicorn backend.app:app --host 0.0.0.0 --port 8000 --workers 1
```

The token is intentionally not printed. Use the same value on the device/client. For the simulator below, the one-shot check script handles the token automatically.

On the laptop, open `http://desk-assistant.local:8000/health`. Expect:

```json
{"status":"ok","protocol":1}
```

This is a local development service: device and command endpoints require the token, but HTTP/WS traffic is unencrypted. Use a trusted private network; add TLS before using it on a shared network. Don't forward port 8000 to the internet. The device registry is in memory, so run one worker.

## 3. Prove the messaging loop without hardware

Install test dependencies:

```sh
.venv/bin/python -m pip install -r requirements-dev.txt
.venv/bin/python -m pytest -q
.venv/bin/python scripts/check_roundtrip.py
```

The roundtrip check starts a temporary localhost server on an available port, generates an ephemeral token, connects a simulated StackChan, and checks:

```text
Registered stackchan-simulator
ptt_pressed -> set_face(listening)
ptt_released -> set_face(idle)
PASS: button events, face commands, acknowledgments, heartbeat
```

It then stops its server. It doesn't affect the server you started in step 2. The simulator proves the protocol, not the physical robot. There is no microphone recording yet; releasing the test button returns directly to idle.

## 4. Prepare StackChan with ESP-IDF

Before flashing custom firmware, test the factory microphone, speaker, touch, display, camera, and head movement. Keep the factory recovery instructions available.

Use the course's ESP-IDF toolchain, not Arduino IDE. The native C project in `firmware/` starts at `app_main()`, prints a boot message, Wi-Fi MAC address, and heartbeat, and supports a configurable Wi-Fi/Pi health test. Configure the SSID in `idf.py menuconfig` before testing networking. See [firmware setup and flashing](firmware/README.md). The existing Mac installation is ESP-IDF 5.5.0 at `/Users/ajbull/esp/esp-idf`.

The real StackChan-to-Pi HTTP health test, native display/touch test, authenticated WebSocket touch/face round trip, and local microphone/voice-playback test have passed on hardware. The short startup tone was not audible and has been lengthened for diagnosis. The next step is [encrypted audio echo](docs/https-audio-echo.md): pair the Pi certificate, upload PCM over HTTPS, validate its echo, and play it back. Software tests and firmware compilation pass; this encrypted hardware round trip still needs verification. Local test modes remain available.

## Backend endpoints

| Endpoint | Authentication | Purpose |
| --- | --- | --- |
| `GET /health` | None | Liveness and protocol version |
| `GET /devices` | Bearer token | Connected devices, pending commands, last result |
| `POST /devices/{device_id}/commands` | Bearer token | Send a validated face command; returns 202 when sent |
| WebSocket `/device` | Bearer token in upgrade headers | Registration, events, commands, acknowledgments |

HTTP command body:

```json
{"name":"set_face","args":{"state":"thinking"}}
```

A 202 response means sent, not executed. `reported_face` updates only after the matching successful device acknowledgment. Failed acknowledgments leave the last confirmed face unchanged. Pending commands are not retried automatically. Reconnect clears the old session and pending state.

## Next milestones

1. Real StackChan touch event and face command roundtrip.
2. Local microphone capture and reply-audio playback.
3. Cloud speech recognition, AI text response, and speech synthesis.
4. MCP tools and external lamp servo.
5. PIR arrival wake, local timers, and requested camera images.

Design and coding assistance should be attributed according to the course policy. Read and test each part before submitting or demonstrating it.
