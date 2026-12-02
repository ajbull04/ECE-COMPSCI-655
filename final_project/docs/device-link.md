# Real StackChan to Pi round trip

The local display and touch test passed on the robot. This milestone replaces direct local face changes with backend commands. Audio, camera capture, and actuators are still absent.

## Update the Pi software

On the Mac, copy the backend and helper scripts without overwriting any Pi token:

```sh
rsync -av \
  --exclude='.venv' --exclude='__pycache__' --exclude='.pytest_cache' \
  --exclude='.env' --exclude='.openai*' --exclude='.state/' --exclude='.device-token' --exclude='firmware/' \
  /Users/ajbull/ECE655/ECE-COMPSCI-655/final_project/ \
  ajbull@172.28.103.33:~/desk-assistant/
```

In the Pi's SSH terminal, stop the previous backend with Ctrl+C and start it using the new helper:

```sh
cd ~/desk-assistant
.venv/bin/python scripts/run_backend.py
```

The helper creates `.device-token` once with owner-only permissions and reuses it on subsequent starts. It overrides an old `DESK_DEVICE_TOKEN` environment value. Leave the server running. Don't start a second process on port 8000.

## Pair the firmware

On the Mac, exit the serial monitor with Ctrl+] and run:

```sh
cd /Users/ajbull/ECE655/ECE-COMPSCI-655/final_project
scp ajbull@172.28.103.33:~/desk-assistant/.device-token .device-token
python3 scripts/pair_stackchan.py --host 172.28.103.33
```

The token is transferred over SSH and is not printed or supplied as a command-line argument. Keep it out of chat. `.device-token`, the local firmware `sdkconfig`, and generated build files are ignored by Git. The pairing helper keeps existing Wi-Fi settings, enables the Pi device link, sets the Pi URLs, and selects ESP-IDF's larger single-app partition (1500 KiB in the installed 5.5.0 version). The application offset remains 0x10000; no flash erase is needed.

This development milestone uses plain WebSocket transport. Its token authenticates clients but does not encrypt traffic. Only test touch events and face commands with this link. Add verified TLS before carrying speech/images or enabling physical actions on a shared network. The pairing token also authorizes the current test command endpoint; it is not a cloud AI API key.

## Build and flash

```sh
. /Users/ajbull/esp/esp-idf/export.sh
cd /Users/ajbull/ECE655/ECE-COMPSCI-655/final_project/firmware
idf.py -p /dev/cu.usbmodem11301 flash monitor
```

The image contains the device token. Do not upload or commit that compiled image.

Expected log sequence:

```text
UI READY: touch events will go through the backend
StackChan IP: ...
BACKEND LINK READY: stackchan-01, protocol 1
TOUCH SENT TO PI: ptt_pressed
FACE APPLIED: listening
BACKEND COMMAND: set_face -> listening (ack=ok)
TOUCH SENT TO PI: ptt_released
FACE APPLIED: idle
BACKEND COMMAND: set_face -> idle (ack=ok)
```

The Pi logs registration, touch events, and matching command acknowledgments. The robot shows red error eyes while it waits for a backend connection and cyan idle once registration succeeds. Holding the screen then turns it green only after a Pi command. Other supported face states are thinking (magenta), speaking (yellow), and error (red X eyes).

## Verify that the Pi is actually involved

1. Hold and release the screen and check both the robot logs and Pi logs.
2. Stop the Pi server with Ctrl+C. Within the transport timeout, StackChan should turn red. Touching it should not turn it green; the monitor reports that the backend is not ready.
3. Restart with `.venv/bin/python scripts/run_backend.py`. The robot should reconnect automatically with the same token and return to cyan idle.
4. Press and release again. Events from the disconnected interval must not replay.

Receiving and applying a face command occurs in a worker task. The firmware acknowledges only after drawing completes. A bounded queue separates touch polling, WebSocket callbacks, and rendering. Connection generations discard queued input from an old session. Application heartbeats run every 20 seconds, separately from WebSocket ping/pong.

## Troubleshooting

- HTTP 403 during the WebSocket handshake: confirm the Pi was restarted with `run_backend.py`, copy its current token again, run the pairing helper, rebuild, and flash.
- No backend link despite a passing health check: confirm the WebSocket URL ends in `/device`, the Pi is listening on port 8000, and network access allows a persistent connection.
- Duplicate device ID: close the previous device session or allow its timeout to expire before reconnecting. The default ID is `stackchan-01`.
- If the Pi IP changes, re-run `pair_stackchan.py --host NEW_IP` and flash.
- To restore the previous local-only test, disable **Desk assistant > Enable Pi device link instead of local touch feedback** in menuconfig and flash.

The HTTP health probe still runs but does not prove that the authenticated WebSocket is registered. Look for `BACKEND LINK READY` and acknowledged face commands.
