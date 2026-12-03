# Local microphone and speaker test

The robot's native display/touch test, Wi-Fi health check, and authenticated touch-to-Pi command round trip have passed on hardware. This next step checks the AW88298 speaker amplifier and ES7210 microphones independently of network media transport or cloud AI.

## Enable the test

Exit the serial monitor with Ctrl+]. On the Mac:

```sh
. /Users/ajbull/esp/esp-idf/export.sh
cd /Users/ajbull/ECE655/ECE-COMPSCI-655/final_project/firmware
idf.py menuconfig
```

Under **Desk assistant**, enable **Local microphone/speaker test (bypasses Pi device link)**. Keep **Enable local display and touch test** enabled. The existing Pi link settings, token, and Wi-Fi settings are retained; the WebSocket client is simply not started while this local audio test is active.

Default speaker volume is 60, adjustable in the same menu from 10 to 75. The initial recorded microphone channel is 0 (left), adjustable to 1 (right) for diagnosis.

Save, exit, and flash:

```sh
idf.py -p /dev/cu.usbmodem11301 flash monitor
```

No Pi software update or new pairing is required for this local test. The HTTP health probe continues, so leaving the Pi backend running is useful, but no voice data or touch events are sent to it in this mode.

## Hardware checks

1. After startup, listen for a short 440 Hz tone.
2. Wait for `LOCAL AUDIO READY` in the monitor.
3. Hold your finger on the screen and say a short phrase, such as "hello desk assistant". The face turns green.
4. Release after one or two seconds. The face turns yellow and you should hear your own voice, then it returns to idle.
5. Repeat and check that both playback and recording still work.

Expected logs include:

```text
SPEAKER TEST: playing short startup tone
LOCAL AUDIO READY: hold screen and speak; release for playback (max 2 seconds)
LOCAL RECORDING STARTED
LOCAL RECORDING: ... samples, ... ms, selected channel 0
MIC LEVELS: left peak=... rms=...; right peak=... rms=...
LOCAL PLAYBACK STARTED
LOCAL AUDIO CYCLE COMPLETE
```

At the configured limit (ten seconds with PSRAM, two without), recording stops at the buffer limit and waits for release before playback. Very short taps may capture no useful audio. Presses during playback do not start or queue a new recording; release and press again after playback finishes.

## Data handling and implementation

No cloud service or audio endpoint is involved. A ten-second, 16 kHz, 16-bit mono buffer uses 320,000 bytes of PSRAM. Legacy configurations without PSRAM retain a two-second, 64,000-byte internal buffer. It is cleared after each test cycle and is not written to flash or uploaded. The input I2S channel is stopped outside capture. The codecs are powered for hardware bring-up, but the application does not continuously collect voice while idle.

The physical I2S bus uses stereo 16-bit slots at 16 kHz. One microphone channel is selected for the mono test recording; playback duplicates it into both slots. GPIOs are MCLK 0, BCLK 34, LRCK 33, speaker data 13, and microphone data 14. Direct IDF I2S reads/writes use bounded timeouts; hardware codec configuration and volume/gain use Espressif's codec library.

Audio setup reuses the head's initialized native I2C bus. It enables AXP2101 ALDO1 at 1.8 V and ALDO2 at 3.3 V, then toggles AW9523 P0.2 for audio reset without changing the LCD or touch reset pins. The codec addresses are amplifier 0x36 and ADC 0x40 in 7-bit notation. Espressif's codec adapter takes their shifted 8-bit forms.

The official `esp_codec_dev` 1.5.4 shared sources and the two required codec drivers are bundled under `firmware/components/esp_codec_dev` with their Apache-2.0 license. Source files are unchanged; local CMake/Kconfig select only the required drivers. This remains native ESP-IDF without Arduino.

## If it fails

- **No startup tone:** send speaker/codec/I2S errors and the startup logs. Confirm the original factory speaker worked before flashing. Try a modest volume adjustment in menuconfig if the tone is merely quiet.
- **Tone works but voice is silent:** send `MIC LEVELS` and the selected channel. If one channel shows a useful signal and the other does not, select the active channel and reflash.
- **Distorted or clipped voice:** peak values repeatedly near 32768 suggest clipping. Send the levels before increasing playback volume; microphone gain and I2S format may need adjustment.
- **Read timeouts, reset, or codec failure:** send the first error and nearby logs. A successful compile does not validate physical codec operation.

To return to the previously verified Pi-mediated touch test, disable the local audio test in menuconfig and flash. Existing Pi pairing remains in the local configuration.

After this passes: configure verified TLS, transfer a recording to the Pi, return playable audio, then add speech recognition, cloud AI, and speech synthesis.

References:

- [Espressif CoreS3 audio driver reference](https://github.com/espressif/esp-bsp/blob/master/bsp/m5stack_core_s3/src/bsp_audio.c)
- [Espressif CoreS3 power control reference](https://github.com/espressif/esp-bsp/blob/master/bsp/m5stack_core_s3/src/bsp_feature_en.c)
- [Espressif codec library 1.5.4](https://components.espressif.com/components/espressif/esp_codec_dev/versions/1.5.4)
