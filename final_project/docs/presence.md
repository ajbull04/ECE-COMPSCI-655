# PIR arrival wake

Hardware: M5Stack Unit PIR U004, plugged into **StackChan PORT.C** using its
four-wire Grove cable. Its **white DOUT wire maps to GPIO18**, not yellow GPIO17.
Black is ground and red is the shared 5 V rail. The lamp remains on PORT.B GPIO9.
Native ESP-IDF configures GPIO18 as a digital input; no Arduino code is used.

References: [Unit PIR pin map](https://docs.m5stack.com/en/unit/Unit_PIR),
[StackChan port map](https://docs.m5stack.com/en/StackChan).

## Enable and flash

On the Mac, exit the serial monitor with Control+], then run:

```bash
cd /Users/ajbull/ECE655/ECE-COMPSCI-655/final_project
python3 scripts/configure_presence.py --enable --idle-seconds 20
. /Users/ajbull/esp/esp-idf/export.sh
cd firmware
idf.py -p /dev/cu.usbmodem11301 build flash monitor
```

The helper retains Wi-Fi, TLS pairing, speaker volume, lamp calibration, camera,
and head configuration. It enables shared Grove power using the same verified
setup as the external servo. No Pi update is required for this local milestone.

## Hardware check

1. Keep the PIR still and point its white dome toward the desk approach area.
2. Wait for `PIR STARTED: PORT.C GPIO18 ...` and the 30-second settling period.
3. After `PIR READY`, leave the sensor's view quiet for at least two seconds.
   Simply being still may suffice; if it stays high, step outside its view.
4. Approach or wave across the sensor. Expect `PIR SIGNAL: motion`,
   `MOTION DETECTED: arrival wake`, and `PRESENCE FACE: awake`. The face briefly
   shows wider green eyes and then returns to idle. The PIR itself holds its
   high signal for about two seconds and can extend it during continued motion.
5. After 20 seconds without motion or a voice/display interaction, expect
   `PRESENCE FACE: sleeping` and dim closed eyes. Move in view again to wake it.
6. Hold the screen and speak normally. Presence updates yield to listening,
   thinking, speaking, and error faces. Test the servo and a timer as before.

The arrival log has a 30-second cooldown and requires a new quiet-to-motion
transition. A constantly high input is not treated as repeated arrivals. There
is also a 300 ms input debounce. An active voice session does not queue a later
greeting or wake animation; the user already has the assistant's attention.

For normal use, choose a longer face inactivity timeout, for example:

```bash
cd /Users/ajbull/ECE655/ECE-COMPSCI-655/final_project
python3 scripts/configure_presence.py --enable --idle-seconds 120
```

Rebuild and flash after configuration changes. `--disable` removes local PIR
handling after another flash. Disabling presence does not turn off shared Grove
power needed by the lamp servo.

## Scope and limitations

The local wake stage handles **motion-to-face feedback**. It does not automatically
record audio, call cloud AI, capture images, move motors, or switch the lamp.
Push-to-talk remains the only microphone trigger. Sleeping means a closed-eye
face, not MCU deep sleep or switching off the LCD backlight: networking, timers,
and physical commands keep running.

A PIR detects changes in infrared radiation. It cannot identify you, prove that
you entered the dorm, or reliably detect someone sitting still. The sensor may
also react to the robot moving if mounted on a moving part; use a stationary
mount. The Pi telemetry and MCP readout described below now share these local
readings; they do not cause automatic AI calls or hardware actions.

If no motion is logged, check that the cable is in PORT.C and inspect the startup
power errors. If only `motion` is logged and never `quiet`, allow the scene to
settle away from heat/movement. The software cannot verify the sensor's physical
supply or position. Do not move it to PORT.B without changing the pin mapping.

Validation: host tests compile and execute the same C policy used by firmware,
covering startup suppression, debounce, quiet re-arm, cooldown, and no delayed
arrival from a held-high signal. Configuration tests check preserved credentials
and hardware settings, private file permissions, and invalid-duration rejection.
Physical sensor detection and face transitions require the hardware check above.

## Pi telemetry and MCP motion queries

The robot includes a `presence` object in its existing authenticated HTTPS
`/actuators/poll` request, usually every few seconds. No extra sensor polling
connection is created. The snapshot contains `state` (`disabled`, `warming_up`,
`ready`, or `error`), debounced `motion`, and `last_motion_age_ms`. Motion and age
are null while unavailable; age stays null until a post-warmup high sample has
been observed. The sample is copied under a firmware critical section so its
64-bit timestamp cannot tear between tasks. A sensor task that stops updating
for over five seconds is reported as an error.

The Pi keeps only the latest report in memory. It adds elapsed monotonic time
to the reported age and marks data stale after ten seconds without an update.
A backend restart starts unavailable until the next device report. The robot's
last-motion history resets on its own reboot. Ages are approximate: they refer
to the most recent high PIR signal, not the precise instant a person moved,
and include sampling/network delay. Continued motion may extend the high signal.
Warmup or unavailable data is never treated as proof of no movement.

`GET /sensors/motion` requires the device token and HTTPS and returns
`Cache-Control: no-store`. Older firmware remains compatible with the updated
backend, but it reports PIR data as unavailable. Update the Pi **before** flashing
new firmware: an old backend rejects the added telemetry field.

### Update the Pi backend

On the Mac:

```bash
rsync -av \
  --exclude='.venv' --exclude='__pycache__' --exclude='.pytest_cache' \
  --exclude='.env' --exclude='.openai*' --exclude='.device-token' \
  --exclude='.tls/' --exclude='.state/' --exclude='firmware/' \
  /Users/ajbull/ECE655/ECE-COMPSCI-655/final_project/ \
  ajbull@172.28.103.33:~/desk-assistant/
```

In the Pi backend terminal, stop the server with Control+C and restart it:

```bash
cd ~/desk-assistant
.venv/bin/python scripts/run_backend.py --tls
```

No dependency or API-key changes are needed. Next, on the Mac, exit the serial
monitor with Control+] and rebuild/flash:

```bash
cd /Users/ajbull/ECE655/ECE-COMPSCI-655/final_project/firmware
. /Users/ajbull/esp/esp-idf/export.sh
idf.py -p /dev/cu.usbmodem11301 build flash monitor
```

This retains the existing PIR setting and sleep timeout. If presence was never
enabled, use `configure_presence.py --enable` as shown above before flashing.

### Check the live telemetry without AI

In a second Pi SSH terminal, after startup settling:

```bash
cd ~/desk-assistant
.venv/bin/python scripts/motion_cli.py
```

Move near the PIR and run it again. For fresh ready data, expect:

```json
{
  "ok": true,
  "state": "ready",
  "motion_detected": true,
  "last_motion_seconds_ago": 0.2,
  "recent_motion_detected": true,
  "recent_window_seconds": 60,
  "occupancy": "unknown"
}
```

The output also includes sensor/report-age metadata and a limitation note.
`motion_detected` becomes false once the PIR goes quiet; `recent_motion_detected`
can remain true for up to sixty seconds since its last high sample. With no
motion since startup, the last-motion age is null, not a made-up timestamp.
The CLI exits nonzero for warming, stale, disabled, or unavailable readings.
It uses the Pi's existing token and public certificate and makes no cloud call.

### Ask through the MCP tool

Hold the screen and ask **“Any recent motion?”** or **“When was the last motion?”**
The existing voice pipeline advertises the new read-only `get_motion_status`
tool with no arguments. The Pi MCP server reads the same in-memory state as the
HTTPS endpoint. Look for `MCP TOOL: get_motion_status ok=True` in backend logs.
Sensor transitions are logged as `PIR TELEMETRY: state=... motion=...`, without
logging each unchanged poll.

This query does not capture images, move motors, switch lights, or start an
additional recording. If the robot disconnects, a tool query returns stale
status and null motion fields instead of claiming the room is empty. PIR cannot
identify the user or determine occupancy even with fresh data. A disconnected
physical GPIO sensor may look like a quiet signal; this design has no electrical
sensor-health feedback. Firmware error status covers detected initialization or
task failures, not proof that the cable is attached.

Additional tests cover strict telemetry validation, authenticated HTTPS routes,
legacy firmware, aging without refreshing reports, stale-data suppression,
unchanged actuator dispatch, and real MCP reads without queuing any action.
