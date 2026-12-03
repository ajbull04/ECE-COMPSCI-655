# StackChan companion behavior

This extends the working native ESP-IDF project and Pi backend in `final_project`.
It reuses the existing display, audio worker, verified head servo protocol,
authenticated HTTPS poll, persistent timer store, and real in-process MCP server.
It does not replace the robot with factory AI firmware or use Arduino.

The existing push-to-talk, camera/person search, PIR telemetry, lamp PWM, and
requested timer alarms remain separate operations. Lamp mounting/calibration
values are retained by the companion configuration helper.

## Activity, expression, and personality

**Activity** is the actual state: idle, focusing, sleeping face, listening,
thinking, speaking, alarm, or error. **Expression** is a temporary eye/LED cue
drawn over that activity. Ending a cue redraws the current activity rather than
restoring an old face. The display bar/mouth and audio state continue to report
what the robot is doing. **Personality** is Pi policy, not an animation state.

| Preset | Playfulness | Talkativeness | Behavior |
| --- | ---: | ---: | --- |
| Quiet | 0.35 | 0 | Visual reactions; never starts speech |
| Companion | 0.50 | 0.25 | Default: warm, restrained visual behavior; occasional comments |
| Chatty | 0.65 | 0.65 | More speech opportunities; still obeys suppression rules |

The two levels can be adjusted independently. Quiet remains a hard prohibition
on unsolicited speech even if its talkativeness number is changed. All presets
still answer explicit push-to-talk requests and sound requested alarms.

| Cue | Local trigger or tool | Display and optional motion |
| --- | --- | --- |
| Curious | Short tap, beginning a hold, NFC tap, waking from PIR sleep | Wide eyes, blink, small relative pitch tilt |
| Focused | Focus session start | Calm eyes; idle head gestures suppressed |
| Confused | Failed voice exchange or AI clarification cue | Uneven eyes, blink, small diagonal head offset |
| Delighted | Fresh focus-end alarm completes, or requested finish | Bright green eyes, one small proud nod |
| Playful | Short tap within 15 seconds after celebration, or requested play cue | Sideways glance, exaggerated wink, small yaw/pitch gesture |

Head movement requires **both firmware opt-in and Pi permission**, plus valid
head feedback. It is skipped during audio activity, active focus, requested
hardware work, or a busy head driver. Eyes can react while listening without
moving the microphone. Skipped head work is dropped, not played after the user
finishes talking. On interruption, torque is released; an old return-to-pose
command is not queued. Gesture targets are measured relative to the current
pose. Expression cues stay within 12 degrees yaw and 5 degrees pitch, inside yaw -75..75 /
pitch 5..35 bounds. Opt-in wide idle looks use the separate range below. No automatic boot pose is commanded.

## Event and priority design

```mermaid
flowchart LR
  T[Touch / PIR / NFC / alarm completion] --> E[Local event and cue scheduler]
  E --> V[Activity + expression display]
  E --> L[Low-brightness body LEDs]
  E --> H[Optional cancellable head worker]
  E --> P[Existing HTTPS poll: recent events]
  P --> B[Pi personality, focus, quiet hours, cooldowns]
  B --> M[MCP controls and status]
  B -->|eligible fresh opportunity only| A[Cloud wording and speech]
  A -->|bounded, short-lived PCM| W[Separate download worker]
  W --> S[Single audio owner]
```

The local scheduler uses timestamps and a small replaceable cue slot; it does
not sleep through an animation. Touch cancels decorative head work and optional
speech. Alarms preempt decoration and interrupt unsolicited speech. Camera/head
and lamp commands cancel decorative work before acting. Only the existing audio
worker owns microphone and speaker hardware; downloaded comment PCM is handed
to it after generation/context checks. Downloads do not block the cue scheduler.
Large comment buffers prefer PSRAM and preserve internal heap for Wi-Fi/TLS.

A short screen tap is now a visual interaction. Hold for about **250 ms**, then
speak when the listening state appears. Clips are bounded to ten seconds with PSRAM; legacy builds without PSRAM retain two seconds.
This avoids sending quick decorative taps to cloud AI. The body touch pads are
not added as inputs by this implementation; the existing screen is the touch input.

In the normal activity profile, local idle opportunities occur at jittered intervals of **90–240 seconds**, with
no catch-up queue. Most do nothing. Idle gestures require a recent interaction,
fresh Pi context, idle activity, no focus, and no quiet hours. Repeated curious
gestures are suppressed. Playfulness controls gesture chance independently of
talkativeness. PIR motion does not start repeated head gestures while already
awake and is never treated as identity or mood.

The Pi evaluates an optional comment only for a fresh `idle_opportunity` event.
Ordinary status/telemetry polls never ask AI whether to act. Speech requires
recent engagement (60–900 seconds ago), idle activity, no focus, no quiet hours,
no dismissal, and a cooldown. In the normal activity profile, Companion starts with a 30-minute cooldown; Chatty
with 10 minutes. The random chance is small even when eligible. An ignored
comment increases backoff; direct engagement resets the missed-initiative count.
Dismissal suppresses new comments for at least an hour. Cooldown attempts and
context survive a backend restart in private `.state/companion.json`.

Default quiet hours are **22:00–08:00 America/New_York**. Quiet hours suppress
ambient behavior, body LEDs (except the requested alarm indicator), and unsolicited speech; explicit answers/alarms
remain available. Local cue context expires after 30 seconds without a fresh
poll: ambient initiative stops while the last known focus state is retained.

Cloud generation is started only after local policy allows it. It has an
8-second deadline and no retries. A comment is at most eight seconds of PCM and
expires shortly after its opportunity. Focus, quiet mode, dismissal, busy state,
late arrival, transfer failure, or insufficient memory drops it. Fetches and
cue offers are single delivery, not queues for later replay. The initiative
model has no tools, camera image, or microphone recording; it suggests wording
from validated context. Direct conversation has approved expression/personality
MCP tools. No camera or microphone mood inference is used.

## Install: Pi first, then firmware

On the Mac, sync the backend and helpers:

```bash
rsync -av \
  --exclude='.venv' --exclude='__pycache__' --exclude='.pytest_cache' \
  --exclude='.env' --exclude='.openai*' --exclude='.device-token' \
  --exclude='.tls/' --exclude='.state/' --exclude='firmware/' \
  /Users/ajbull/ECE655/ECE-COMPSCI-655/final_project/ \
  ajbull@172.28.103.33:~/desk-assistant/
```

In the Pi backend terminal, Control+C and restart:

```bash
cd ~/desk-assistant
.venv/bin/python scripts/run_backend.py --tls
```

Existing API key, TLS pairing, and dependencies are reused. Update the backend
before the firmware: older servers reject the new optional poll field.

For the first test, enable **eyes and LEDs**, leaving head gestures and NFC off.
On the Mac, exit the monitor with Control+] and run:

```bash
cd /Users/ajbull/ECE655/ECE-COMPSCI-655/final_project
python3 scripts/configure_companion.py --enable
. /Users/ajbull/esp/esp-idf/export.sh
cd firmware
idf.py -p /dev/cu.usbmodem11301 build flash monitor
```

Look for `COMPANION READY`. The helper does not change head calibration, lamp
angles, presence configuration, microphone channel, Wi-Fi or speaker volume.

## Quick visual and focus checks

In another Pi SSH terminal:

```bash
cd ~/desk-assistant
.venv/bin/python scripts/companion_cli.py status
.venv/bin/python scripts/companion_cli.py cue curious
.venv/bin/python scripts/companion_cli.py cue confused
.venv/bin/python scripts/companion_cli.py cue delighted
.venv/bin/python scripts/companion_cli.py cue playful
```

Run cues one at a time; each lasts roughly 2.4 seconds. The reply reports an
**offer**, not a hardware acknowledgment. Observe the eyes. LED darkness during
quiet hours is expected. Tap during a cue, then hold and speak: direct interaction
should continue normally and no old head motion should start afterwards.

Test focus with an explicitly requested **10-second alarm**:

```bash
.venv/bin/python scripts/companion_cli.py preset quiet
.venv/bin/python scripts/companion_cli.py focus 10
```

Expect calm eyes during focus, then the existing alarm and delighted eyes. Tap
again soon after celebration for a playful wink. Quiet mode still sounds that
requested alarm. A focus alarm delivered over ten seconds late does not trigger
an old celebration. Normal requested alarm delivery retains its existing
five-minute late-delivery limit.

Other controls:

```bash
.venv/bin/python scripts/companion_cli.py preset companion
.venv/bin/python scripts/companion_cli.py settings --playfulness 0.8 --talkativeness 0.1
.venv/bin/python scripts/companion_cli.py settings --playfulness 0 --talkativeness 0.6
.venv/bin/python scripts/companion_cli.py focus 1500
.venv/bin/python scripts/companion_cli.py finish-focus
.venv/bin/python scripts/companion_cli.py cancel-focus
.venv/bin/python scripts/companion_cli.py dismiss
```

Choose `finish-focus` **or** `cancel-focus` for an active session. Cancel removes
only the focus alarm, leaving unrelated timers intact. Quiet settings can be
changed with `settings --quiet-start 22 --quiet-end 8 --timezone America/New_York`.
Status shows cooldown/suppression and fresh device capability flags. Comments
are intentionally rare; no immediate comment after selecting Companion is normal.

Through voice, try “Start focus for one minute,” “Use Quiet mode,” “Be playful,”
or “Stop starting conversations.” The MCP tools are `start_focus_session`,
`end_focus_session`, `set_personality`, `get_companion_status`, `show_expression`,
and `dismiss_companion`. Existing timer, camera, motion and lamp tools remain.

## Faster activity for demonstrations

Activity level is separate from personality and the two 0–1 levels:

| Activity level | Local opportunities | Maximum visual chance | Maximum speech chance | Base speech cooldown |
| --- | --- | --- | --- | --- |
| normal | 90–240 seconds | 25% | 20% | Chatty 10 minutes; otherwise 30 minutes |
| lively | 30–60 seconds | 75% | 60% | 2 minutes |
| demo | 8–15 seconds | 100% | 100% | 30 seconds |

Actual chance is scaled by playfulness (visuals) or talkativeness (speech).
Focus, quiet hours, Quiet mode, sleep, freshness, dismissal, and ignored-comment
backoff still apply. Demo automatically returns to normal after ten minutes,
including across a backend restart. It permits more cloud speech calls during
that window. The faster profiles alternate curious/playful visuals at higher
playfulness; confused/focused/delighted remain tied to their actual events.
Head amplitudes and limits are unchanged.

After updating/restarting the Pi and flashing the new firmware, on the Pi:

```bash
cd ~/desk-assistant
.venv/bin/python scripts/companion_cli.py preset chatty
.venv/bin/python scripts/companion_cli.py settings --playfulness 1 --talkativeness 1 --idle-gestures on --movement on
.venv/bin/python scripts/companion_cli.py activity demo
```

Tap once to provide recent engagement, then leave it idle and awake. Expect
opportunities every 8–15 seconds; a particular cue can still be skipped if busy,
repeated too recently, or blocked by the rules. Speech is not guaranteed every
30 seconds: cooldown, generation time, and missed-engagement backoff also apply.
Status shows `demo_remaining_seconds`; the serial monitor logs `ACTIVITY PROFILE`.
Use `activity lively` for sustained increased activity or `activity normal` to
restore the original cadence. These commands do not disable quiet hours; use
the existing `settings --quiet-hours off` only when desired for testing.

## Optional small head-gesture test

Perform this once the head's path is clear. On the Mac:

```bash
cd /Users/ajbull/ECE655/ECE-COMPSCI-655/final_project
python3 scripts/configure_companion.py --enable --gestures
. /Users/ajbull/esp/esp-idf/export.sh
cd firmware
idf.py -p /dev/cu.usbmodem11301 build flash monitor
```

The helper requires the previously tested head feature to be enabled. On the Pi:

```bash
cd ~/desk-assistant
.venv/bin/python scripts/companion_cli.py settings --idle-gestures off --movement on
.venv/bin/python scripts/camera_cli.py move 0 15
.venv/bin/python scripts/companion_cli.py cue curious
```

The explicit camera move establishes a pose inside the existing permitted band.
A gesture refuses a starting pose outside that band rather than recentering the
head automatically. Verify the small tilt and return, then test interruption by
tapping. Repeat with delighted and playful. Actual travel/clearance still needs
physical verification; software bounds are not a substitute for that check.

After testing, `settings --idle-gestures on` permits rare ambient gestures.
`settings --movement off` disables companion head gestures while leaving
requested camera movement available.

## Optional NFC input

The native ST25R3916 driver is **experimental until tested on this robot**. It
uses NFC-A WUPA/ATQA presence detection at the onboard address 0x50, not UID
identification, NDEF/card contents, emulation, or tag writes. It samples in its
own low-priority task with bounded waits and turns the RF field off between
samples. A held tag triggers once; remove it for about two seconds before the
next tap. A tag already held against the reader at boot is ignored until removed
and tapped again. An unavailable reader leaves the rest of the assistant running.

Enable it with `configure_companion.py --enable --nfc` and rebuild/flash. Add
`--gestures` as well only if retaining tested head gestures. Look for `NFC READY`,
then hold a removable NFC-A tag near the reader until `NFC TAP` appears.
`companion_cli.py status` reports `nfc_available` once the device polls.
Default NFC behavior is a curious visual cue. To bind any detected NFC-A tag to
starting/finishing a 25-minute focus session:

```bash
.venv/bin/python scripts/companion_cli.py settings --nfc-action toggle_focus --nfc-focus-seconds 1500
```

Use `settings --nfc-action curious` to restore visual-only behavior. This mapping
does not authenticate who tapped the tag.

## Validation and remaining physical checks

Automated tests cover policy suppression, random no-ops, event deduplication,
single comment delivery, stale/late results, cancellation, ignored/dismissed
backoff, separate settings, persistence, quiet hours, focus alarms and unrelated
timers, authenticated HTTPS, real MCP tools, Realtime text-input mocks, preserved
hardware configuration, and native relative gesture bounds. No live AI calls
are used by the tests. Native builds cover full companion features, companion
disabled, and the older HTTPS echo mode.

The new faces/LEDs, interruption behavior, actual small head travel, and NFC
detection need staged hardware tests after flashing. The NFC path is optional
and is not claimed physically verified. No device was flashed while the lamp
servo was being mounted.

Hardware references: [StackChan-BSP](https://github.com/m5stack/StackChan-BSP),
[PY32 RGB implementation](https://github.com/m5stack/StackChan-BSP/blob/main/src/drivers/PY32IOExpander/PY32IOExpander.cpp),
[M5Unit-NFC](https://github.com/m5stack/M5Unit-NFC),
[Realtime text input](https://developers.openai.com/api/docs/guides/realtime-conversations).

## Slow, wider idle looks

After updating the backend and firmware, first verify requested head movement
with `scripts/camera_cli.py move 0 15`, then individual -45/45 degree moves. Keep
cables slack and the head's travel clear. New slow motion is build-tested but
requires this physical check. Enable the optional behavior on the Pi:

```bash
cd ~/desk-assistant
.venv/bin/python scripts/companion_cli.py settings --movement on --idle-gestures on --wide-looks on --look-angle 45
```

Eligible idle cues now make a slow horizontal look in a random direction and
return to the measured starting pose. `look_angle` is the relative excursion
(10..75 degrees); absolute yaw is clamped to -75..75 degrees and stored hardware
limits still apply. Pitch stays unchanged. Taps and other direct expressions
retain their small gestures. A tap cancels a look without replaying its return.
Focus, quiet hours, recent engagement, cadence and playfulness gates still apply.
These decorative idle looks do not capture images or call AI. Speech attention is a separate event-driven path described below.

For a short demonstration, use `companion_cli.py activity demo`, tap and release
the robot, then leave it idle. Demo opportunities occur every 8..15 seconds;
with high playfulness, a wide look can last several seconds. Demo expires after
10 minutes. To return to small idle gestures:

```bash
.venv/bin/python scripts/companion_cli.py settings --wide-looks off
```

An AI camera search remains explicitly requested: `camera_cli.py find --wide`
or say “Search wider for me.” See [camera search](camera-search.md).

## Find and center before speaking

`face_before_speech` defaults to true. Before a direct spoken reply, the backend
attempts a bounded camera search and visually verifies centering. It may reuse a
centered observation made within the same voice exchange if it is under five
seconds old. A new conversation invalidates the previous cached observation
because idle head movements may have occurred. If vision is unavailable, several
people are visible, or centering fails, a directly requested answer still plays.
Alarms bypass camera attention.

For an unsolicited comment, the existing local opportunity and all focus, quiet,
engagement, cooldown and dismissal gates must pass first. The companion movement
permission must also be enabled. Only then does the Pi search and center. If no
single person is confirmed centered, it drops the comment without generating
speech. No camera request is made from status polling, and there is no continuous
tracking or camera-based identity/mood inference. Images are transient in RAM;
this adds paid cloud vision requests on eligible speech events.

Attention checks at most five views (0, -35, 35, -70, 70 degrees yaw), then makes
small, bounded corrections using normalized image coordinates supplied by the
vision model. A fresh image must verify each correction. The target is the face
center, or upper body if no face is visible, within 12% of the image width and
15% of its height from center. It stops on ambiguity, uncertainty, a lost person,
a joint limit, diverging corrections, eight total frames, or a deadline. Optional
attention has up to 70 seconds; direct-reply attention up to 40 seconds while
respecting the existing 155-second voice deadline. This can add noticeable latency.
These are build/offline tests, not physical centering calibration.

The Pi sends `attention_busy` to pause idle motion during finding, centering and
comment preparation. Touch/focus/dismissal cancels an optional speech pipeline;
checks between camera operations prevent old observations from producing further
moves. Already delivered physical commands retain their existing once-only ACK
behavior. `companion_cli.py status` reports `finding_person`.

After syncing the Pi and flashing the firmware, first test with yourself as the
only person in view, slightly off center:

```bash
cd ~/desk-assistant
.venv/bin/python scripts/camera_cli.py find --wide --center
```

Success must include `"centered": true` after a fresh verification image. If it
moves farther away, it stops and reports that the camera axis signs need checking.
Change only the affected axis, then retest:

```bash
.venv/bin/python scripts/companion_cli.py settings --camera-yaw-sign -1
# Or, if only vertical correction is reversed:
.venv/bin/python scripts/companion_cli.py settings --camera-pitch-sign -1
```

Both signs default to +1; the required directions must be checked on the actual
camera/mount. The limits remain yaw -75..75 and pitch 5..35. Once centering works:

```bash
.venv/bin/python scripts/companion_cli.py settings --face-before-speech on --movement on --idle-gestures on --wide-looks on --look-angle 60 --playfulness 1
```

At playfulness >=0.7, direct visual reactions now include alternating larger
side glances (up to 10 degrees yaw) and stronger nods (up to 5 degrees pitch).
The native decorative yaw guard is 12 degrees. Quiet/focus gates and interruption
still apply. Use `activity demo` for frequent opportunities during video testing;
it expires after ten minutes. A requested AI response or optional comment is
preceded by camera attention as described above. To disable automatic speech
attention while retaining manual search, use `settings --face-before-speech off`.
