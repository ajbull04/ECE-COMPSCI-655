# Camera input and requested person search

New MCP tools:

- `look_at_scene(question)` takes a fresh snapshot and answers a question about it.
- `move_camera(yaw, pitch)` moves the **built-in** head servos within a small range.
- `find_person()` checks up to three nearby views, stopping when people are visible.

“Find me” means **look for a visible person**, not identify who they are. If several
people are visible, it reports ambiguity. It does not enroll faces, recognize a
specific person, continuously track anyone, or scan automatically in the background.
The first search checks forward and approximately 25° to either side at a single
tilt. It cannot cover an entire dorm or guarantee that it will find someone.

Lamp calibration stays postponed. These are the robot body's original serial
servos, independent of the external Servo Kit 180 on PORT.B.

## 1. Update the Pi

On the Mac, sync the backend:

```bash
rsync -av \
  --exclude='.venv' --exclude='__pycache__' --exclude='.pytest_cache' \
  --exclude='.env' --exclude='.openai*' --exclude='.device-token' \
  --exclude='.tls/' --exclude='.state/' --exclude='firmware/' \
  /Users/ajbull/ECE655/ECE-COMPSCI-655/final_project/ \
  ajbull@172.28.103.33:~/desk-assistant/
```

On the Pi, stop the backend with Control+C and install the current requirements.
Pillow is the new dependency; it converts the camera's raw RGB565 data to JPEG.

```bash
cd ~/desk-assistant
.venv/bin/python -m pip install -r requirements.txt
.venv/bin/python scripts/run_backend.py --tls
```

Keep the backend running. Its existing OpenAI key and paired TLS files are reused.

## 2. Start with snapshots, with head movement disabled

On the Mac, exit the serial monitor with Control+], then:

```bash
cd /Users/ajbull/ECE655/ECE-COMPSCI-655/final_project
python3 scripts/pair_stackchan.py --host 172.28.103.33 --tls --assistant
python3 scripts/configure_camera.py --snapshots
. /Users/ajbull/esp/esp-idf/export.sh
cd firmware
idf.py -p /dev/cu.usbmodem11301 build flash monitor
```

This enables the board's PSRAM and native GC0308 camera driver. It preserves
Wi-Fi, microphone, speaker, and external-lamp settings. It does not enable head
motion. After boot, verify that PSRAM is detected and normal Pi health checks pass.

In another **Pi SSH terminal**, request a local snapshot:

```bash
cd ~/desk-assistant
.venv/bin/python scripts/camera_cli.py snapshot
```

This makes **no OpenAI call**. The image is explicitly saved to
`~/desk-assistant/.state/camera-test.jpg` on the Pi. The robot should log
`CAMERA SNAPSHOT UPLOADED: 153600 bytes RGB565 320x240`.

On the **Mac**, copy and open the picture:

```bash
scp ajbull@172.28.103.33:~/desk-assistant/.state/camera-test.jpg \
  /Users/ajbull/Documents/Codex/2026-10-18/i-x20/outputs/camera-test.jpg
open /Users/ajbull/Documents/Codex/2026-10-18/i-x20/outputs/camera-test.jpg
```

Confirm it shows the current scene with sensible colors and orientation. Take a
second snapshot after moving an object to verify freshness. Then ask the robot
an ordinary question to check that recording/playback still works after capture.

If the image is flipped, rerun the configuration with `--flip 1` or `--mirror 1`
as appropriate and flash again. Report sideways images or incorrect colors before
using the vision results to guide movement.

## 3. Test cloud image understanding

On the Pi:

```bash
.venv/bin/python scripts/camera_cli.py look "Describe what is in front of you."
```

This takes a fresh image and sends it to OpenAI's **Responses API with strict
JSON Schema output**, using `gpt-6.1-terra` by default. The existing Realtime
model still handles voice; the two model settings are independent. The same Pi
API key is reused. Image analysis incurs API usage.

The result includes a brief description, a generic visible-person count, and
coarse image-relative position. It does not identify anyone. Refusals, incomplete
responses, invalid schemas, and unassessable views are not successful detections.
A null person count stops search rather than treating uncertainty as zero people.
There are no format-repair retries. Each view makes one bounded image request.

To select another vision model, set `DESK_VISION_MODEL` in the Pi backend's
startup environment. It must support image input, strict Structured Outputs,
and `reasoning.effort=none`. This does not alter `DESK_OPENAI_MODEL` for voice.
A model-access error is reported with its HTTP status; inspect project access
before changing credentials.

You can also hold the screen and ask **“What do you see?”** Keep requests short;
voice recording now allows up to ten seconds with PSRAM.

## 4. Enable and test the built-in head motors

Only after the camera image works, enable head motion on the Mac:

```bash
cd /Users/ajbull/ECE655/ECE-COMPSCI-655/final_project
python3 scripts/configure_camera.py --motion
. /Users/ajbull/esp/esp-idf/export.sh
cd firmware
idf.py -p /dev/cu.usbmodem11301 build flash monitor
```

Keep the head's path clear and give attached cables slack. M5Stack recommends the
USB connection on the base for operation with head movement. If moving the USB
cable changes the serial port name, check `ls /dev/cu.*` and update the flash port.

Expect joint feedback logs and `HEAD READY`. Firmware reads joint positions before
allowing a move. It does not command a boot pose or rewrite servo EEPROM limits.
Head motion remains unavailable if valid feedback cannot be read or if a joint
is in continuous-rotation mode. Don't force the head by hand while it is powered.

On the Pi, test small, slow movements individually:

```bash
.venv/bin/python scripts/camera_cli.py move 0 10
.venv/bin/python scripts/camera_cli.py move 5 10
.venv/bin/python scripts/camera_cli.py move 0 10
```

Each successful move should log `HEAD MOVE VERIFIED`, using feedback rather than
only acknowledging a UART write. Current limits are yaw **−75° to +75°**, pitch
**5° to 35°**. Coordinates follow the official BSP's joint-zero convention, not
the external servo's 0–180° convention. Verify direction and that the image changes
with the head. If it strains, stalls, or moves unexpectedly, stop and share the
joint feedback logs before trying the search.

## 5. Try the requested search

On the Pi:

```bash
.venv/bin/python scripts/camera_cli.py find
```

Or hold the robot's screen and say **“Find me.”**

It checks `(yaw=0, pitch=15)`, then `(-25, 15)`, then `(25, 15)`, stopping early:

- One visible person: stops at that view and reports the observation. This is
  facing a view containing a person, not precision centering or continuous tracking.
- Several visible people: stops and reports ambiguity; it does not select an identity.
- No person in three views: returns to `(0, 15)` and says nobody was visible in
  those limited views. It does not conclude the room is empty.
- Capture, motion, or vision failure: stops sending further scan moves and reports
  the error. Do not assume it returned to center after a failure.

The scan has a 100-second deadline and at most three cloud image checks, one
Responses API request per checked view without automatic retries. A voice
exchange now permits a longer bounded wait for this tool. A scan may take several
seconds or longer on weak Wi-Fi. New push-to-talk presses are ignored while the
current exchange is busy; this version has no voice interruption during a scan.
Timer alarms still play after the audio interaction finishes.

## Wider, slower looks and search

Requested moves now use coordinated position waypoints at about 20 degrees per
second. The software yaw envelope is -75..75 degrees; pitch stays 5..35 degrees.
The driver also checks the stored hardware limits, reads position during travel,
aborts excessive tracking error, and releases torque on completion or failure.
It preserves positional mode and factory calibration. These are broad left/right
turns, not a continuous 360-degree spin. New timing and range need physical testing.
A tap interrupts head movement when the companion is enabled. Interrupted motion
is not replayed or automatically returned to its previous pose.

After updating both the Pi backend and firmware, clear the head's path and test
one command at a time on the Pi:

```bash
.venv/bin/python scripts/camera_cli.py move 0 15
.venv/bin/python scripts/camera_cli.py move -45 15
.venv/bin/python scripts/camera_cli.py move 45 15
.venv/bin/python scripts/camera_cli.py move 0 15
```

Once those work, try larger turns up to 75 degrees. For a requested wider search:

```bash
.venv/bin/python scripts/camera_cli.py find --wide
```

Or say **“Search wider for me.”** The new MCP tool `find_person_wide` checks up to
five views `(0, -35, 35, -70, 70)` at pitch 15, with a 120-second overall deadline.
It stops at a view containing one or several people, or on an uncertain/error
result. With no people visible it returns to center. It does not identify you,
precisely center a person, track continuously, or run without a request. The
original `find_person` tool and plain CLI `find` keep their three-view behavior.
Each checked view can incur one cloud vision request.

## Architecture

`Voice → Realtime tool call → Pi MCP → acknowledged robot command → snapshot/head movement → vision result → spoken reply`

The native camera uses the existing internal I2C bus, not a second driver on the
same pins. Frame data uses the ESP32-S3 LCD_CAM peripheral and PSRAM. Audio remains
on its existing I2S interface; the external lamp remains on LEDC/GPIO9. The head
servos use UART1 at 1 Mbaud, TX6/RX7, with body power control through the PY32
expander. Factory NVS joint-zero values are reused when available; official BSP
fallbacks are used otherwise. No factory calibration is overwritten.

The GC0308 doesn't produce JPEG directly. The robot uploads a bounded raw
320×240 RGB565 frame over authenticated HTTPS. The Pi converts it to JPEG for
viewing and AI input. Captures are tied to a pending command ID and its deadline;
old or unsolicited uploads are rejected. Camera startup explicitly enables the
CoreS3 camera-related ALDO3/BLDO1/BLDO2 rails, preserving other enables and
auxiliary voltage settings. If sensor detection fails, one camera-only ALDO3
power/reset recovery is attempted before capture; no head command is repeated.
`CAMERA POWER` logs supply-register readbacks and the 0x21 I2C probe result.
`DEVICE COMMAND` logs identify whether a failed action was camera capture or motion. Camera capture is deinitialized after
each snapshot, leaving no application video stream running while idle.

The application holds frames transiently in RAM and does not automatically save
them or log image contents. The CLI's explicit `snapshot` command saves a test
file in the ignored `.state/` directory. Cloud image requests follow OpenAI's API
data handling policies; local-only snapshots do not contact OpenAI.

## Rollback

For camera images without motors, configure `--snapshots` and flash again.
To return to the prior voice/timer setup without camera PSRAM:

```bash
cd /Users/ajbull/ECE655/ECE-COMPSCI-655/final_project
python3 scripts/configure_camera.py --disable
. /Users/ajbull/esp/esp-idf/export.sh
cd firmware
idf.py -p /dev/cu.usbmodem11301 build flash monitor
```

This preserves lamp settings and credentials. If a PSRAM boot failure prevents
normal startup, use the usual bootloader/download mode to flash the disabled build.

## Validation status and sources

Offline tests cover frame size/channel conversion, authenticated upload/request
binding, stale-frame rejection, actual MCP tool calls, motion bounds, validated
vision JSON, early stopping, multiple-person ambiguity, and the three-view limit.
The camera/head ESP-IDF build passes. These checks do not establish physical image
quality, servo direction, live image-model access, or reliable person detection;
verify them in the order above before relying on the feature.

Sources: [CoreS3 camera pin map](https://docs.m5stack.com/en/core/CoreS3),
[StackChan hardware](https://docs.m5stack.com/en/StackChan),
[Espressif CoreS3 camera supply enables](https://github.com/espressif/esp-bsp/blob/master/bsp/m5stack_core_s3/src/bsp_feature_en.c),
[official StackChan-BSP](https://github.com/m5stack/StackChan-BSP) at
`e2f3b02dbe7f28e26a02adc72bef3aa2c545e4a0`,
[Espressif camera driver](https://github.com/espressif/esp32-camera) at
`f5257073e2a41c945eb618570a76063b8e4eed18`,
[vision image inputs](https://developers.openai.com/api/docs/guides/images-vision),
[Structured Outputs](https://developers.openai.com/api/docs/guides/structured-outputs),
[vision model](https://developers.openai.com/api/docs/models/gpt-6.1-terra).

## Verified centering and pre-speech attention

For the newer numeric feedback controller, run `camera_cli.py find --wide --center`.
This is separate from the original CLI `find --wide`, which stops at a view
containing a person. With companion `face_before_speech` enabled, voice/MCP find
requests use the centering controller automatically. Search can also precede a
direct reply or an eligible unsolicited comment. See [speech attention setup,
limits and axis calibration](companion.md#find-and-center-before-speaking).

## Diagnosing a failed head move

`head_failed` means the device returned an error, not that the vision model
failed. Use serial `HEAD MOVE ... yaw=... pitch=...` to identify the requested
pose. Updated firmware preserves the driver's error and logs:

- `HEAD UART TIMEOUT`: joint, instruction, register, received byte count.
- `HEAD SERVO STATUS`: checksum-valid nonzero status returned by the servo.
  Short error packets are recognized even when the original request expected data.
- `HEAD LIMIT` / `HEAD START LIMIT`: target or starting position outside stored limits.
- `HEAD TRACKING ERROR` / `HEAD SETTLE TIMEOUT`: feedback did not follow or reach the target.
- `HEAD MOVE ... interrupted=yes`: a newer interaction canceled the requested movement.

Motion commands are not automatically retried. Bounds, pacing and torque-release
behavior remain in effect. A successful camera upload and a passing Pi health
check do not establish that the separate UART head link succeeded.
