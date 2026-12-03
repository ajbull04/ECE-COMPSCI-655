# Arrival, task memory, and focus-session phone checks

These features run in the Pi backend and reuse the existing HTTPS command,
physical acknowledgment, camera and speaker paths. Keep the Pi backend running
manually. No automatic startup or network-recovery work is part of this change.
Offline tests verify the application paths; real lighting, servo movement,
centering and phone recognition must still be checked on the device.

## Update the Pi

From the Mac:

```bash
rsync -av \
  --exclude='.venv/' --exclude='__pycache__/' \
  --exclude='.pytest_cache/' --exclude='.env*' \
  --exclude='.openai*' --exclude='.device-token' \
  --exclude='.tls/' --exclude='.state/' --exclude='firmware/' \
  /Users/ajbull/ECE655/ECE-COMPSCI-655/final_project/ \
  ajbull@172.28.103.33:~/desk-assistant/
```

On the Pi, stop the existing backend with Ctrl+C and restart:

```bash
cd ~/desk-assistant
.venv/bin/python scripts/run_backend.py --tls
```

These additions need no new Python packages and no additional firmware change
beyond the latest companion/head firmware. The startup helper now bounds graceful
shutdown to ten seconds. Use a second SSH terminal for the checks below.

## Motion arrival routine

The PIR wakes the display locally. A fresh, deduplicated arrival event then asks
the Pi to move the calibrated lamp servo to ON=180 degrees. Only after the
successful device ACK does the backend prepare the question:

> What do you want to get completed today?

If `face_before_speech` is enabled, finding/centering must also succeed before
that question. With it disabled, the question can play without camera attention.
This setting can be left off while diagnosing the head-movement issue. The
microphone remains push-to-talk; hold the screen to answer as usual.

Enable on the Pi:

```bash
.venv/bin/python scripts/companion_cli.py settings --arrival-routine on
```

Default arrival cooldown is ten minutes, persisted across backend restarts. This
prevents repeated questions/lamp movements from normal desk motion. For video
rehearsal, shorten it to one minute:

```bash
.venv/bin/python scripts/companion_cli.py settings --arrival-cooldown-seconds 60
```

After PIR warm-up (30 seconds at startup), leave its view quiet for at least two
seconds and approach it. The PIR's own arrival cooldown is 30 seconds. To show
actual sleep-to-wake on video, allow the current five-minute inactivity timeout
before returning. Quiet preset, quiet hours, dismissal, active focus, busy voice
and camera work suppress the routine; missed arrivals are dropped, not queued.
Failed or unacknowledged lamp commands stop the routine without a false success
claim or automatic replay. Successful servo movement does not measure lamp power.

Inspect progress with `companion_cli.py status`: `routines` includes `kind` and
`state`, such as `lamp_failed`, `centering_failed`, or `speech_offered`.

## Persistent task memory

With the updated firmware, hold the screen through the complete request (up to ten seconds with PSRAM), then release. Speak one requested task action at a time:

- “Remember to submit my report.”
- “What tasks do I have?”
- “Mark my report task complete.”
- “Forget my report task.”

The AI uses MCP tools `remember_task`, `list_tasks`, `complete_task`, and
`forget_task`. Tasks persist locally in `.state/tasks.sqlite3`, with active/done
state. Ambiguous completion/deletion requests return candidates instead of
picking a task. Completed tasks are hidden from the ordinary active list.
Remembering a task does not schedule an alarm or phone notification. Only explicit
requests save tasks; the system does not save full conversations or general
personal context. Broader context memory is a future extension.

For an independent local check through authenticated HTTPS:

```bash
.venv/bin/python scripts/task_cli.py remember "Submit the project report"
.venv/bin/python scripts/task_cli.py list
.venv/bin/python scripts/task_cli.py complete "project report"
.venv/bin/python scripts/task_cli.py list --all
.venv/bin/python scripts/task_cli.py forget "project report"
```

The CLI bypasses cloud AI/MCP; spoken tests exercise both. Task text is stored as
data, never executed as instructions. Storage is private and excluded from code
sync/Git. Idempotency records contain identifiers/hashes rather than descriptions.
The database also stores arrival/reminder cooldown timestamps. The current bound
is 200 remembered tasks; forgetting old tasks frees space.

## Focus-session phone reminders

Explicitly enable the feature once:

```bash
.venv/bin/python scripts/companion_cli.py settings \
  --focus-phone-checks on --movement on --focus-check-seconds 120 \
  --phone-warning-cooldown-seconds 300
```

Checks run only during a requested active focus session. After each check,
the system waits the configured interval (default two minutes) before another.
Missed slots are not queued. Before inspecting phone use, it finds and centers a
single person's upper body so hands can be visible. This step is required even
when normal reply attention is disabled. Then it takes up to two fresh snapshots,
separated by two seconds, and asks the vision model about visible active phone use.

A reminder requires both snapshots to report exactly one person with high
confidence and evidence of looking at or tapping a held phone. A phone on the
desk, multiple people, uncertain views, lost targeting or head failure produces
no warning. On confirmation it says:

> Want to put your phone aside and return to your focus session?

Warnings are at least five minutes apart by default. Quiet mode/hours, dismissal,
voice interactions and ending focus suppress or cancel checks. Routine reminders
use the existing interruptible speaker path without enabling ordinary idle
chatter during focus. No camera frames are saved automatically. This uses paid
cloud image requests and may take time; vision observations can be wrong and must
be evaluated in the actual camera view. It is not identity recognition or a
reliable measure of productivity. General camera/mic mood inference is not used.

For video rehearsal, use a long-enough focus session and trigger one check now:

```bash
.venv/bin/python scripts/companion_cli.py focus 300
.venv/bin/python scripts/companion_cli.py check-focus
.venv/bin/python scripts/companion_cli.py status
```

`check-focus` returns once the check is started; it does not mean phone use was
found. Wait for the routine status/result or spoken reminder. After the reminder
cooldown, repeat with the phone on the desk to verify it stays silent. Or cancel
focus to show checks stop:

```bash
.venv/bin/python scripts/companion_cli.py cancel-focus
```

For periodic short rehearsal checks, the minimum check interval is 30 seconds;
the minimum warning cooldown is 60 seconds. Restore 120/300 for normal use. Do not
leave demo settings unintentionally enabled. While the existing head failure is
unresolved, focus checks may stop with `centering_failed`; inspect the detailed
head-driver logs instead of relaxing its limits.
