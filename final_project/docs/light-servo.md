# External desk-light servo

This adds Servo Kit 180 control on **StackChan PORT.B, yellow signal GPIO9**.
Its power and ground must connect to the port's 5 V and GND. With a replacement
cable/adapter, verify those three signals rather than relying on connector shape.
Keep the servo free of the switch during the first movement test.

The ESP32 uses native ESP-IDF LEDC PWM: 50 Hz, 0.5–2.5 ms pulses, with a
configurable angle window. No Arduino dependency is introduced. The driver sends
no PWM movement command at boot. When the external servo is enabled, startup
explicitly enables the shared Grove/MBUS supply through AW9523 BOOST_EN (P1.7)
and BUS_OUT_EN (P0.1), preserving unrelated display/audio/camera controls. This
also powers other devices on the shared bus. The native setup follows
[M5Unified's CoreS3/StackChan power sequence](https://github.com/m5stack/M5Unified/blob/master/src/utility/Power_Class.inl),
including bounded precharge pulses and control-register readback. If the bus is
not already enabled and the AXP2101 does not report a battery, setup refuses to
change the power route; the assembled StackChan normally has a battery.

## 1. Sync and restart the Pi backend

On the Mac:

```bash
rsync -av \
  --exclude='.venv' --exclude='__pycache__' --exclude='.pytest_cache' \
  --exclude='.env' --exclude='.openai*' --exclude='.device-token' \
  --exclude='.tls/' --exclude='.state/' --exclude='firmware/' \
  /Users/ajbull/ECE655/ECE-COMPSCI-655/final_project/ \
  ajbull@172.28.103.33:~/desk-assistant/
```

On the Pi, stop the old backend with Control+C, then:

```bash
cd ~/desk-assistant
.venv/bin/python -m pip install -r requirements.txt
.venv/bin/python scripts/run_backend.py --tls
```

Keep that terminal running. The existing API key and paired TLS files are reused.

## 2. Enable servo test mode and flash

Exit the Mac's serial monitor with Control+], then:

```bash
cd /Users/ajbull/ECE655/ECE-COMPSCI-655/final_project
python3 scripts/pair_stackchan.py --host 172.28.103.33 --tls --assistant
python3 scripts/configure_servo.py --test
. /Users/ajbull/esp/esp-idf/export.sh
cd firmware
idf.py -p /dev/cu.usbmodem11301 build flash monitor
```

The helpers retain Wi-Fi, microphone channel, and speaker volume. Default test
bounds are 60–120 degrees. The placeholder switch positions are **not physical
calibration**: voice light commands remain blocked in test mode.

Expect `SERVO READY: PORT.B GPIO9 ... calibrated=no`. After Wi-Fi connects, the
robot reports its servo capabilities to the Pi every few seconds.

## 3. Test unloaded movement, without a cloud request

With the servo unattached to the switch, use a second Pi SSH terminal:

```bash
cd ~/desk-assistant
.venv/bin/python scripts/light_cli.py test 90
.venv/bin/python scripts/light_cli.py test 95
.venv/bin/python scripts/light_cli.py test 90
```

Run each command after the previous one completes and observe the servo. It
should center, move slightly, then return. Each test sends PWM for 600 ms and
then releases holding torque. The position need not be maintained against load.

Expected serial messages are `SERVO TEST`, `SERVO TEST COMPLETE`, and
`DEVICE ACK SENT`. The Pi CLI should return `"ok": true`. This confirms the
firmware completed the PWM operation; it does not measure the servo's position.
Confirm the physical movement yourself. The CLI uses the local pairing token
and verifies the Pi certificate; it makes no OpenAI request.

If you receive:

- **actuator link offline:** check that the new firmware is flashed, Wi-Fi is
  connected, and the TLS backend is running. Allow a few seconds for polling.
- **servo disabled:** run `configure_servo.py --test`, rebuild, and flash.
- **bad_angle:** the requested angle is outside firmware's configured bounds.
- **acknowledgment missing / unknown result:** inspect the robot before issuing a
  new command. The system deliberately does not retry the movement.
- **ok=true but no movement:** verify signal is GPIO9, ground is shared, and the
  servo has approximately 5 V power. A PWM acknowledgment cannot detect missing
  supply voltage or a reversed replacement adapter. If needed, measure the Grove
  rail. Expect `PORT POWER ENABLED` at startup. A power-initialization error
  prevents the firmware from reporting the external servo ready.

Without a meter, inspect `PORT POWER CONTROLS`, `PORT POWER REGISTERS`, and
`SERVO PWM` in the serial monitor after a test. These read the AW9523 power
control latches/directions/modes and LEDC settings, not physical voltage or
movement. `bus_output=not-enabled` or `boost_output=not-enabled` is a clue to
investigate board power routing; it does not prove that the port has zero volts.
The diagnostic itself does not switch bus power; the servo startup now enables
the supply explicitly. Compare these readings before changing wiring that
previously worked. With both controls verified, the diagnostic should report
`bus_output=enabled boost_output=enabled`. This is register verification, not a
measurement of supply voltage under load.

If the servo buzzes against a stop or the robot resets, disconnect servo power
and resolve the mechanical load/power issue before continuing. Do not manually
force its geared shaft.

## 4. Measure the switch positions

The rest/press/return mode assumes a two-position physical switch with accessible ON and OFF
press locations. A single pushbutton that toggles power needs additional state
feedback to guarantee an explicit on/off action.

1. Send `test 90` with the servo unloaded. Fit the horn so that this position can
   sit clear of the switch. Mount the servo firmly with clearance for movement.
2. Test small increments on one side, such as 88°, then 86°, returning to 90°
   between attempts. Stop as soon as the switch changes position; don't continue
   forcing it. Record the angle and whether it pressed ON or OFF.
3. Repeat on the opposite side, such as 92°, then 94°, again returning to neutral.
4. Record **rest**, **on**, and **off** angles. Reverse the ON/OFF labels if your
   mounting orientation reverses the direction. Do not assume the example angles
   below will fit your lamp.

For a wider test window, use `configure_servo.py --test --min-angle N --max-angle N`
on the Mac and flash again. Specify bounds appropriate to the unloaded mechanism;
the firmware rejects movement outside them.

## 5. Enable the measured positions

On the Mac, substitute **your measured angles**. For example, only if the actual
values were rest=90, on=82, off=103:

```bash
cd /Users/ajbull/ECE655/ECE-COMPSCI-655/final_project
python3 scripts/configure_servo.py --calibrated --rest-angle 90 --on-angle 82 --off-angle 103
. /Users/ajbull/esp/esp-idf/export.sh
cd firmware
idf.py -p /dev/cu.usbmodem11301 build flash monitor
```

The configuration tool requires explicit angles in calibrated mode. After the
robot reports calibrated=yes, test locally on the Pi:

```bash
cd ~/desk-assistant
.venv/bin/python scripts/light_cli.py on
.venv/bin/python scripts/light_cli.py off
```

Each action moves to rest, presses the selected position, returns to rest, and
stops the PWM. The normal press cycle takes about one second.

Then hold the screen and say **“Light on”** or **“Light off.”** Keep phrases short
and hold the screen until the entire command is spoken (up to ten seconds with PSRAM).

## Command architecture and acknowledgments

`Voice → OpenAI function call → Pi MCP set_desk_light → HTTPS robot poll → GPIO9 PWM → robot ACK → spoken confirmation`

The MCP light tool accepts only `state="on"` or `state="off"`; it cannot request
arbitrary angles. Manual servo calibration is a separate authenticated CLI/API
operation. The Pi checks whether the robot is online, enabled, and calibrated.
Its tool result waits for the robot's motion acknowledgment before returning
success to OpenAI. The prompt describes a completed switch press, not an optical
measurement of lamp power. No light-state sensor is implemented yet.

The command poll continues while the voice session waits for its tool result.
It uses a separate worker and LEDC hardware, so it does not take ownership of the
audio codecs. Timer alarms still wait until the audio worker is idle.

Commands have a short deadline, are dispatched only once, and are not persisted
for replay after a backend restart. Duplicate tool-call IDs reuse their result.
If an ACK is lost, the firmware retries the ACK, not the movement. Missing ACKs
produce an **unknown result**, and a new user command is needed to try again.

Motion is not guaranteed exactly once across arbitrary power failures, and
there is no measured lamp state. These are intentional limits of this first
servo-and-switch implementation.

Validation: backend tests exercise MCP calls, authentication, HTTPS-only routes,
calibration gating, bounded input, single dispatch, cancellation, lost ACKs,
and preserved configuration. Servo-enabled ESP-IDF firmware builds with dummy
credentials. Physical movement and switch angles still require the steps above.

Hardware references: [StackChan PORT.B pin map](https://docs.m5stack.com/en/StackChan),
[Servo Kit 180 specifications](https://docs.m5stack.com/en/accessory/Servo_Kit_180).

## Direct endpoint linkage (current measured setup)

The mounted linkage uses OFF=60 degrees and ON=180 degrees. It stays at the
selected endpoint and must not return to a neutral position. Select direct mode
on the Mac:

```bash
cd /Users/ajbull/ECE655/ECE-COMPSCI-655/final_project
python3 scripts/configure_servo.py --calibrated --direct --min-angle 60 --max-angle 180 --on-angle 180 --off-angle 60
. /Users/ajbull/esp/esp-idf/export.sh
cd firmware
idf.py -p /dev/cu.usbmodem11301 build flash monitor
```

`--direct` requires only two distinct measured on/off positions. The stored rest
angle is unused. Each on/off command sends its target PWM for 600 ms, then stops
PWM just like the manual tests. No rest pose is commanded before or afterward,
and startup does not move the servo. This does not provide powered holding torque
or measure whether the lamp actually changed state.

With the backend running, test separately on the Pi:

```bash
cd ~/desk-assistant
.venv/bin/python scripts/light_cli.py off
.venv/bin/python scripts/light_cli.py on
```

Then try the spoken requests “Light off” and “Light on.” The firmware now reports
`calibrated=yes`, allowing the existing AI/MCP light tool. Direct movement logs
`LAMP ENDPOINT`, followed by `LAMP ACTION COMPLETE` on successful PWM completion.

The earlier rest/press/return instructions apply to the alternative press-style
mounting. To use that mode, run calibration without `--direct` and supply all
three measured angles. Running `--test` disables calibrated voice control again.
