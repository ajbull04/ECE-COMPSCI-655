# StackChan native ESP-IDF firmware

Build with the existing course ESP-IDF 5.5.0 installation. This project uses C, `app_main()`, FreeRTOS, and native ESP-IDF components. No Arduino framework or Arduino IDE is used.

## First milestone

The firmware prints a boot banner, ESP-IDF version, Wi-Fi station MAC address, and heartbeat every five seconds. It joins configured Wi-Fi and checks the Pi's health endpoint. Native display/touch, Pi-mediated touch commands, and local microphone/voice playback have passed on hardware. [Encrypted audio echo](../docs/https-audio-echo.md) has also passed on hardware. [OpenAI voice mode](../docs/openai-voice.md), including repeated recording/playback, has passed on hardware. [MCP timer/alarm playback](../docs/timers.md) has also passed a physical test. [External lamp-servo control](../docs/light-servo.md) has passed unloaded motion; mounting calibration is postponed. [Camera snapshots and bounded head motion](../docs/camera-search.md) are implemented and build, ready for physical verification. The short startup tone is still a diagnostic item. [PIR arrival wake](../docs/presence.md) on PORT.C GPIO18 has passed its local physical test. Motion telemetry and MCP queries have passed the hardware check. [Companion expressions and personality](../docs/companion.md) are implemented and build; their staged physical tests are next. Camera and body motor features stay disabled until configured.

Do not copy ESP32-S3-BOX-3 peripheral pin assignments from the course labs: StackChan has different hardware wiring. Display/audio integration will require the correct power-management and IO-expander setup. The ESP-IDF CoreS3 BSP is a useful reference, but StackChan-specific hardware must be checked against the manufacturer's schematics before use.

## Build on the Mac

In a terminal:

```sh
. /Users/ajbull/esp/esp-idf/export.sh
cd /Users/ajbull/ECE655/ECE-COMPSCI-655/final_project/firmware
idf.py set-target esp32s3
idf.py build
```

Use `set-target` for the initial configuration; subsequent builds only need `idf.py build`.

## Connect and flash

First test the robot's factory functions and identify its firmware recovery procedure. Flashing this program replaces the factory application, including its current expressions and voice features. If preserving the exact current firmware is important, make a full flash backup first; don't use `erase-flash` for this initial test.

Connect StackChan to the Mac using a USB data cable. Identify its port by comparing this command's output before and after plugging it in:

```sh
ls /dev/cu.*
```

Replace `YOUR_PORT` below with the newly appearing `/dev/cu...` path:

```sh
idf.py -p YOUR_PORT flash monitor
```

For download mode, M5Stack documents holding the reset button until its internal green LED lights, then releasing it. A port can change after entering download mode, so check it again. The manufacturer recommends the USB connection on the robot's base to avoid a cable interfering with head movement.

Expected log lines include:

```text
Desk assistant native ESP-IDF firmware started
ESP-IDF version: ...
Wi-Fi station MAC: ...
Bring-up: audio, camera and motors are not initialized
Firmware alive, heartbeat=0, free_heap=...
```

Exit the serial monitor with Ctrl+]. The Wi-Fi station MAC is the address to use if registering StackChan for DukeOpen.

## Configure Wi-Fi and test the Pi connection

On the Pi, keep the backend running in your SSH terminal:

```sh
cd ~/desk-assistant
export DESK_DEVICE_TOKEN="$(.venv/bin/python -c 'import secrets; print(secrets.token_urlsafe(32))')"
.venv/bin/python -m uvicorn backend.app:app --host 0.0.0.0 --port 8000 --workers 1
```

This generates a temporary token for later authenticated device messages. The current firmware only calls the public `/health` endpoint and does not need the token yet. Running `scripts/check_roundtrip.py` does not leave the backend running afterward.

From the Mac, verify that the Pi endpoint is reachable:

```sh
curl --connect-timeout 5 http://172.28.103.33:8000/health
```

Expect `{"status":"ok","protocol":1}`. The Pi address may change, so use its current address if different.

Exit the StackChan serial monitor, then on the Mac:

```sh
. /Users/ajbull/esp/esp-idf/export.sh
cd /Users/ajbull/ECE655/ECE-COMPSCI-655/final_project/firmware
idf.py menuconfig
```

Open **Desk assistant** and set:

- **Wi-Fi network name**: exact SSID for the network the robot should join.
- **Wi-Fi password**: empty for an open network, or the password for WPA2-personal. Enterprise authentication is not supported by this initial firmware.
- **Raspberry Pi health URL**: `http://172.28.103.33:8000/health`, updated if the Pi address changed.

Save and exit. The SSID intentionally defaults to empty, leaving networking disabled until configured. Credentials are kept in local `sdkconfig` and the compiled image; neither should be committed with secrets. This first plaintext HTTP test sends only a health request. Authentication and TLS for device commands/media will be addressed before sensitive data is transmitted on a shared network.

```sh
idf.py -p /dev/cu.usbmodem11301 flash monitor
```

Verify the serial port again if it changes after unplugging the robot. Expect:

```text
StackChan IP: ...
PI HEALTH CHECK PASSED: backend protocol 1
```

The request repeats about every 30 seconds while connected. Wi-Fi failures retry at five-second intervals after disconnect events. If Wi-Fi joins but HTTP fails, check the Pi process and IP, network isolation, and any captive portal. A single successful laptop-to-Pi SSH connection does not prove StackChan-to-Pi access.

## Next implementation steps

1. Wi-Fi and the Pi `/health` endpoint have passed on the user's hardware.
2. The native local display/touch test has passed on physical hardware.
3. The paired touch-event/face-command round trip has passed on hardware.
4. Local voice playback passed. Verify TLS/audio echo using `../docs/https-audio-echo.md`.
5. Add MCP-backed lamp control, PIR arrival detection, local timers, and requested camera capture.

References:

- [StackChan hardware, schematics, pin map, and download mode](https://docs.m5stack.com/en/StackChan)
- [ESP-IDF CoreS3 BSP reference](https://components.espressif.com/components/espressif/m5stack_core_s3)
