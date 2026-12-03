# Encrypted audio round trip

Local microphone capture and voice playback have passed on StackChan. This milestone sends the clip to the Pi over authenticated HTTPS, checks the returned echo, and plays the received audio. No cloud account, AI key, transcription, or speech synthesis is needed yet.

## 1 Update the Pi

Exit an active serial monitor with Ctrl+]. On the Mac:

```sh
rsync -av \
  --exclude='.venv' --exclude='__pycache__' --exclude='.pytest_cache' \
  --exclude='.env' --exclude='.openai*' --exclude='.state/' --exclude='.device-token' --exclude='.tls/' --exclude='firmware/' \
  /Users/ajbull/ECE655/ECE-COMPSCI-655/final_project/ \
  ajbull@172.28.103.33:~/desk-assistant/
```

## 2 Start the Pi HTTPS server

In the Pi's SSH terminal, stop the old server with Ctrl+C, then run:

```sh
cd ~/desk-assistant
.venv/bin/python scripts/setup_tls.py --host 172.28.103.33
.venv/bin/python scripts/run_backend.py --tls
```

Leave it running on port 8443. The pairing token remains in `.device-token`. The TLS identity is stored under `.tls/`, with a private key readable only by its owner. The setup helper uses the system OpenSSL command and requires no extra Python dependencies. If `openssl` is missing on the Pi, install it with `sudo apt install openssl`.

The certificate includes the Pi's IPv4 address and `desk-assistant.local`. It is self-signed and explicitly trusted by the paired client, rather than accepted through disabled verification. Its private key stays on the Pi. A same-address setup reuses the identity; replacing it requires `--replace` and re-pairing clients.

## 3 Copy the public certificate and pair

On the Mac:

```sh
cd /Users/ajbull/ECE655/ECE-COMPSCI-655/final_project
scp ajbull@172.28.103.33:~/desk-assistant/.tls/server.crt firmware/main/pi-server-cert.pem
scp ajbull@172.28.103.33:~/desk-assistant/.device-token .device-token
python3 scripts/pair_stackchan.py --host 172.28.103.33 --tls --audio-echo
```

Do not copy `server.key`. The certificate and token are transferred using the established SSH connection. The helper preserves the SSID, password, microphone channel, and volume. It enables TLS and audio echo, updates the Pi URLs to port 8443, and increases the main task stack for TLS. In this audio test mode, physical touch and face transitions are managed locally; the earlier WebSocket command demo is temporarily bypassed.

The device has no battery-backed wall clock available to this firmware. Pairing stores the Mac's current UTC time as a boot-time baseline for certificate validity checks. SNTP starts after Wi-Fi connects to correct the clock online. This is a prototype clock bootstrap, not a persistent real-time clock. Keep the Mac/Pi time correct and re-pair if the certificate changes or the device is used long after pairing. Hostname and certificate verification stay enabled.

Before flashing, check HTTPS from the Mac:

```sh
curl --cacert firmware/main/pi-server-cert.pem https://172.28.103.33:8443/health
```

Expect `{"status":"ok","protocol":1}`. Do not add `-k`; fix the address, certificate, or clock if verification fails.

## 4 Flash and test

```sh
. /Users/ajbull/esp/esp-idf/export.sh
cd /Users/ajbull/ECE655/ECE-COMPSCI-655/final_project/firmware
idf.py -p /dev/cu.usbmodem11301 flash monitor
```

Wait for `LOCAL AUDIO READY`, then hold the screen, speak a short phrase, and release. The capture limit is ten seconds with PSRAM, or two seconds in legacy configurations without it.

Expected behavior:

- Green face while recording.
- Magenta thinking face while transferring the clip.
- Yellow face while playing the Pi's returned PCM.
- Cyan idle afterward, or red on failure.

Expected robot logs:

```text
Clock bootstrapped from pairing time for certificate validation
AUDIO MODE: Pi HTTPS echo; recordings are sent only after release
HTTPS AUDIO UPLOAD: ... bytes
HTTPS AUDIO ECHO VERIFIED: ... bytes, CRC32=...
LOCAL PLAYBACK STARTED
LOCAL AUDIO CYCLE COMPLETE
```

Expected Pi log:

```text
AUDIO ECHO: received ... bytes (... ms); returning PCM
```

The returned bytes replace the robot's recording buffer. Length and CRC32 are checked before playback. TLS provides transport integrity and server verification; CRC32 is an additional debug check, not authentication. On failure, the firmware does not silently fall back to local playback, so hearing a successful cycle alongside the echo verification log demonstrates the network round trip.

## Data handling

`POST /audio/echo` requires the pairing token, HTTPS, `Content-Type: application/octet-stream`, and `X-Audio-Format: pcm_s16le_16000_mono`. It accepts 1 to 32,000 complete 16-bit mono samples (up to 64,000 bytes), with bounded body collection and an upload timeout. The Pi returns identical PCM with `Cache-Control: no-store`; it does not write recordings to disk or send them to any third party. The robot clears the clip after each cycle.

The startup test is now a one-second 880 Hz tone with about 200 ms of silent audio first. This is a diagnostic change for the previously inaudible short tone; it is not yet verified on hardware. The known codec adapter's redundant I2S-disable messages can still appear when changing between recording and playback.

## Troubleshooting

- **HTTPS fails on both Mac and robot:** check the server process, Pi IP, and port 8443. The previous plain HTTP server on port 8000 is no longer running.
- **Mac verifies HTTPS, robot does not:** check clock-seed logs, the embedded certificate path, and that the newly paired image was flashed. Send the first TLS error rather than disabling verification.
- **HTTP 401:** copy the current `.device-token` again, run pairing, rebuild, and flash.
- **HTTP 426:** audio was sent over HTTP; use HTTPS.
- **HTTP 413/422:** the payload exceeded the limit or did not match the agreed format.
- **Pi IP changed:** run `setup_tls.py --host NEW_IP --replace` on the Pi, copy its new public certificate, and re-pair with `--host NEW_IP`.
- **Cloud keys:** none are used in this milestone. After the echo passes, replace the echo processing with speech recognition, cloud AI reasoning, and speech synthesis behind backend interfaces.

## Local verification

```sh
.venv/bin/python -m pytest -q
.venv/bin/python scripts/check_https_echo.py
```

The second command launches a temporary real TLS server, checks a full-size audio echo, rejects the wrong certificate and hostname, rejects unauthenticated audio, and stops the server. It uses synthetic PCM and temporary test identities, not personal recordings or production credentials.
