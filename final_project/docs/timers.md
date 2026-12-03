# Voice-controlled timers and robot alarms

The working voice loop now has its first real actions:

- “Thirty-second timer” → `set_timer(duration_seconds=30)`.
- “How much time is left?” → `list_timers()`.
- “Cancel all timers” → `cancel_timers()`.

Keep phrases short: microphone capture allows up to ten seconds with PSRAM (two in legacy builds). If a
duration is unclear, the assistant is instructed to ask rather than invent one.
An individual-timer cancellation request should prompt clarification; this
milestone's cancellation tool cancels **all** active timers.

## Architecture

1. StackChan records a deliberate press and sends PCM to the Pi over paired HTTPS.
2. The Pi opens its OpenAI Realtime voice session and advertises three function
   tools discovered from the Pi's MCP timer server.
3. On a completed function call, the Pi validates the tool name and arguments,
   invokes the MCP tool, and sends the result back to OpenAI.
4. OpenAI generates the spoken confirmation. Tool results, rather than an early
   spoken promise, determine whether the action succeeded. Audio generated before
   a tool result is discarded. Further tools are disabled in the confirmation.
5. The Pi saves the countdown in `.state/timers.sqlite3`. It does not need a cloud
   connection to determine when a saved timer is due.
6. StackChan polls the authenticated `/alarms/next` HTTPS endpoint about every two
   seconds while idle. A separate task handles networking; the existing audio
   worker exclusively owns microphone and speaker access.
7. When due, StackChan plays three alternating alarm pulses using the configured
   speaker volume and then sends `POST /alarms/{alarm_id}/ack`.

This is actual MCP using the official Python SDK, pinned to `mcp==2.3.0`. Its
server and client communicate through the SDK's in-memory transport within the
Pi process. No additional listening port or remote MCP URL is required. OpenAI
selects a function; the Pi bridges that call to the local MCP client/server. The
timer service is not hosted inside OpenAI or the ESP32.

## Update the system

On the Mac, exit the serial monitor with **Control+]** if it is open, then sync:

```bash
rsync -av \
  --exclude='.venv' --exclude='__pycache__' --exclude='.pytest_cache' \
  --exclude='.env' --exclude='.openai*' --exclude='.device-token' \
  --exclude='.tls/' --exclude='.state/' --exclude='firmware/' \
  /Users/ajbull/ECE655/ECE-COMPSCI-655/final_project/ \
  ajbull@172.28.103.33:~/desk-assistant/
```

In the Pi backend terminal, stop the server with **Control+C** and run:

```bash
cd ~/desk-assistant
.venv/bin/python -m pip install -r requirements.txt
.venv/bin/python scripts/run_backend.py --tls
```

The MCP SDK requires Python 3.11 or newer. Your existing OpenAI key, paired
certificate, and pairing token are reused. Keep the backend running.

On the Mac, enable the updated firmware configuration and flash:

```bash
cd /Users/ajbull/ECE655/ECE-COMPSCI-655/final_project
python3 scripts/pair_stackchan.py --host 172.28.103.33 --tls --assistant
. /Users/ajbull/esp/esp-idf/export.sh
cd firmware
idf.py -p /dev/cu.usbmodem11301 build flash monitor
```

The helper retains your Wi-Fi, speaker volume, and microphone channel. It also
sets the Pi alarms URL using the paired IP address. Never disable certificate
checking to work around connection errors.

## Test the speaker alarm without spending API credits

With the new firmware connected and idle, open a second SSH terminal on the Pi:

```bash
cd ~/desk-assistant
.venv/bin/python scripts/timer_cli.py set 5
```

This invokes the real MCP timer tool locally without contacting OpenAI. About
five seconds later, plus polling/network delay, StackChan should show its yellow
speaking face and play three pulses. Expected serial messages:

```text
ALARM RECEIVED: ...
ALARM PLAYBACK STARTED
ALARM PLAYBACK COMPLETE
ALARM ACK SENT: ...
```

The Pi backend should log `ALARM ACKNOWLEDGED`. If playback succeeds but its
acknowledgment fails, StackChan retries the acknowledgment without replaying the
alarm during the same boot. To inspect or cancel timers locally:

```bash
.venv/bin/python scripts/timer_cli.py list
.venv/bin/python scripts/timer_cli.py cancel
```

## Test the voice-to-action loop

Hold the screen, say **“Thirty-second timer”**, and release. Listen for a spoken
confirmation, then wait for the robot's alarm. The Pi should log:

```text
TIMER SET: id=... duration=30 seconds
MCP TOOL: set_timer ok=True
AI VOICE COMPLETE: ...
ALARM ACKNOWLEDGED: id=...
```

Then set another timer and say **“Cancel all timers”** before it is due. Verify
the cancellation tool log and that no alarm plays. Finally, set a short timer
and ask a separate question while it is counting down: if it expires while the
robot is recording, waiting for OpenAI, or speaking, the alarm should play after
that interaction finishes. These timing and physical playback checks still need
the actual hardware.

## Defined behavior and limits

- Whole-second durations from **1 second to 24 hours**, with at most eight active
  timers. No repeating alarms or calendar/time-of-day alarms yet.
- Timer state survives backend restarts. The Pi must remain powered on and have
  a correct system clock. This is not a wake-from-power-off alarm clock.
- While idle, delivery is normally a few seconds after expiry; a busy or
  disconnected robot can delay it. Alarms older than five minutes are marked
  missed rather than played after a long absence.
- Playback is a short, bounded three-pulse sound. It does not ring indefinitely
  or require dismissal. Presses during alarm playback are ignored.
- Timers are for **one paired robot**. Multi-device routing is not implemented.
- A tool call ID is persisted so repeating the same call cannot create another
  timer or reset its deadline. One tool action is supported per voice exchange;
  ask for multiple actions separately.
- If the timer is saved but cloud speech subsequently fails, the timer **remains
  active**. Ask for active timers or use the local CLI before repeating the set
  command, which would be a new user request.
- Delivery is acknowledged after the firmware's successful playback operation,
  not by an acoustic sensor. If power is lost after sound playback but before
  acknowledgment, the same alarm can sound again after reboot within the grace
  period. Exactly-once physical playback cannot be guaranteed.
- Cancelling an alarm that has already been handed to the audio worker may not
  stop a pulse already starting. Cancellation prevents future pending delivery.
- The server logs timer IDs and durations, not audio or transcripts. The private
  SQLite state directory is ignored by Git and excluded from sync commands.

References: [OpenAI Realtime function calling](https://developers.openai.com/api/docs/guides/realtime-conversations),
[official MCP Python SDK](https://github.com/modelcontextprotocol/python-sdk).
