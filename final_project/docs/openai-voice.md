# First OpenAI voice exchange

This milestone replaces the HTTPS echo with an AI-generated spoken answer:

`StackChan mic (16 kHz) → verified HTTPS → Pi → OpenAI Realtime → Pi → verified HTTPS → StackChan speaker (24 kHz)`

The Pi uses `gpt-realtime-2.1-mini` over a server-side authenticated WebSocket.
This is speech-to-speech: separate transcription and text-to-speech services are
not needed. The Pi resamples the two-second recording to 24 kHz before sending it.
It collects the complete reply, then returns raw PCM with a content length.
StackChan plays 256-sample chunks directly to its speaker rather than allocating
a complete reply buffer. This is not live full-duplex conversation: playback
starts after the cloud reply finishes. The microphone is closed during playback.

Each press opens a new cloud session, with no conversation memory. The voice-only milestone has passed on hardware. The updated backend now adds [MCP timer tools and robot alarm delivery](timers.md).
Only deliberate push-to-talk clips are sent. Clips and transcripts are not saved
by our application or included in its logs; OpenAI's API data policies still apply
to cloud processing. Tell anyone trying the demo that the voice is AI-generated.

## 1. Create an OpenAI API key

Follow the [OpenAI API quickstart](https://developers.openai.com/api/docs/quickstart).
Create a project secret key at <https://platform.openai.com/api-keys> and check the
project's API billing/quota and access to `gpt-realtime-2.1-mini`. Do not paste the
key in chat, firmware, Git, or terminal command arguments. Usage can incur API
charges. Configure usage alerts in the API dashboard.

## 2. Sync the updated backend from the Mac

Exit the ESP-IDF serial monitor with **Control+]** if it is open. On your Mac:

```bash
rsync -av \
  --exclude='.venv' --exclude='__pycache__' --exclude='.pytest_cache' \
  --exclude='.env' --exclude='.openai*' --exclude='.device-token' \
  --exclude='.tls/' --exclude='.state/' --exclude='firmware/' \
  /Users/ajbull/ECE655/ECE-COMPSCI-655/final_project/ \
  ajbull@172.28.103.33:~/desk-assistant/
```

Install the current requirements when syncing: the timer extension adds the MCP SDK.

## 3. Configure the key on the Pi and start the backend

Connect from your Mac:

```bash
ssh ajbull@172.28.103.33
```

On the Pi, stop the old backend with **Control+C** in its running terminal. Then:

```bash
cd ~/desk-assistant
.venv/bin/python -m pip install -r requirements.txt
.venv/bin/python scripts/configure_openai.py
.venv/bin/python scripts/run_backend.py --tls
```

Paste the key only at the hidden prompt from `configure_openai.py`; typing will
not appear. The script stores it in `.openai.json` with owner-only permissions.
This file and its temporary file are ignored by Git. Keep this backend terminal
running. A successful server start does not yet prove the API key works: the
cloud connection happens when you actually ask a question.

The backend loads `.openai.json` at startup. An explicitly set `OPENAI_API_KEY`
or `DESK_OPENAI_MODEL` environment variable takes precedence over the saved file.
Restart the backend after changing credentials or the model.

## 4. Pair and flash the AI firmware from a second Mac terminal

The paired token and public certificate from your working HTTPS echo are reused.
The Pi's private TLS key and OpenAI key stay on the Pi.

```bash
cd /Users/ajbull/ECE655/ECE-COMPSCI-655/final_project
python3 scripts/pair_stackchan.py --host 172.28.103.33 --tls --assistant
. /Users/ajbull/esp/esp-idf/export.sh
cd firmware
idf.py -p /dev/cu.usbmodem11301 build flash monitor
```

The pairing helper retains Wi-Fi, microphone channel, and speaker volume. It
enables AI mode and disables the echo mode. It does not copy your API key.
If the Pi's TLS certificate has been rotated, first copy its public certificate:

```bash
scp ajbull@172.28.103.33:~/desk-assistant/.tls/server.crt \
  /Users/ajbull/ECE655/ECE-COMPSCI-655/final_project/firmware/main/pi-server-cert.pem
```

Then rerun pairing and flash. If the Pi's IP changes, update the certificate,
pairing, and commands using the existing HTTPS echo guide.

## 5. Try a short question

Wait for the healthy Wi-Fi connection and audio-ready message. Hold the screen,
say **“Tell me a joke”**, then release. The recording limit is still **two
seconds**, so keep the first questions short.

- Green/listening: capturing your recording.
- Thinking: uploading the recording and waiting for the cloud reply.
- Yellow/speaking: playing the AI-generated answer.
- Idle: ready for another press.
- Error: check the Pi and serial logs, then try another press.

Expected Pi message: `AI VOICE COMPLETE: input=... bytes, reply=... bytes`.
Expected robot message: `AI VOICE PLAYBACK COMPLETE: ... bytes at 24000 Hz`.
The spoken answer must respond to the question rather than repeat the recording.
Ask a second question to check that the audio hardware switches back to 16 kHz
recording correctly after 24 kHz playback.

## Limits and recovery

- One cloud request at a time; a second request returns HTTP 429 without another
  cloud call. Automatic cloud retries are disabled.
- Cloud request deadline: 75 seconds. Replies are limited to 30 seconds of PCM;
  instructions request one sentence of at most 25 words.
- HTTP 502: inspect the Pi's safe error message; check the saved key, model access,
  API billing/quota, and Pi internet access. Raw provider errors are not printed.
- HTTP 422: press was too short, or the audio format was invalid.
- Transport/certificate failures: use the existing HTTPS echo test to isolate the
  Pi connection from the cloud connection. Never disable certificate checking.
- To return to the working echo, pair with `--tls --audio-echo` instead of
  `--tls --assistant`, then rebuild and flash.
- [Lamp servo](light-servo.md) and [camera/search](camera-search.md) now have separate staged test guides. Presence sensing, longer recordings, conversation memory, and interruption remain later milestones.

## Validation status

Repeated live voice exchanges have now passed on hardware. Offline tests cover the Realtime event sequence and audio conversion, failed and
oversized replies, missing credentials, authenticated HTTPS routing, variable
reply sizes, and concurrent requests. ESP-IDF AI-mode firmware builds with dummy
credentials. These automated checks make no cloud calls. Physical timer delivery remains to be tested using the timer guide.

References: [Realtime WebSockets](https://developers.openai.com/api/docs/guides/realtime-websocket),
[manual push-to-talk events](https://developers.openai.com/api/docs/guides/realtime-conversations),
[model](https://developers.openai.com/api/docs/models/gpt-realtime-2.1-mini).
The [older speech API](https://developers.openai.com/api/docs/guides/text-to-speech)
is being retired, so this new integration uses Realtime.
