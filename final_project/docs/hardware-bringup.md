# StackChan display and touch test

This local test passed on the physical robot. It verifies native ESP-IDF hardware drivers independently of backend commands. The HTTP health test continues to run independently. For the next mode, see [real device pairing and test](device-link.md).

## Expected behavior

- After boot, the 320 by 240 display shows cyan eyes, a smile, and a bottom status bar.
- Hold a finger on the screen: the face and bar turn green and the mouth opens.
- Release: the idle cyan face returns.
- The monitor prints `LOCAL TOUCH TEST: ptt_pressed` and `ptt_released`.
- No audio is recorded and no touch event is sent to the Pi in this test.

The head's screen is the input here, not the three-zone touch sensor on the robot body. Motors, camera, audio codecs, and body LEDs are not initialized.

## Flash from the Mac

Keep the Pi backend running so you can also verify that networking still works. Exit an existing serial monitor with Ctrl+], then run:

```sh
. /Users/ajbull/esp/esp-idf/export.sh
cd /Users/ajbull/ECE655/ECE-COMPSCI-655/final_project/firmware
idf.py -p /dev/cu.usbmodem11301 flash monitor
```

The build uses your existing Wi-Fi settings. In `idf.py menuconfig`, **Desk assistant > Enable local display and touch test** defaults to enabled. To return to the network-only test, disable that option and flash again.

Look for:

```text
Power controller ID: ...
Touch firmware ID: ...
LOCAL UI READY: hold the screen for listening face; release for idle
PI HEALTH CHECK PASSED: backend protocol 1
```

This code is compiled locally before delivery but must still be validated on the physical robot. If the display stays blank, is distorted, or initialization fails, send the `desk_ui` errors and touch firmware ID. Do not substitute ESP32-S3-BOX-3 pin assignments.

## Implementation

The head's I2C bus uses SDA 12 and SCL 11. The code accesses the AXP2101 at 0x34, AW9523 at 0x58, and FT6336U touch controller at 0x38 using native ESP-IDF I2C APIs. It reads and modifies only the display/touch reset GPIO settings and the backlight output. The SPI display uses SCLK 36, MOSI 37, DC 35, and CS 3.

The code reads touch firmware register 0xA6 to distinguish the documented ILI9342C (0x10) and ILI9342E (0x12) revisions. It uses Espressif's revision E initialization table for the latter. An unknown ID is logged, with the same default-to-C behavior used by the reference BSP; inspect hardware results before continuing.

The ILI9341-compatible panel driver is the unmodified official Espressif v1.2.0 C source, packaged locally under `firmware/components/esp_lcd_ili9341` with its Apache-2.0 license. No Arduino dependency or course lab application code is used. The local native board glue handles power and reset instead of importing the full CoreS3 BSP, which includes hardware not needed at this stage.

Rendering uses a 5 KB DMA stripe buffer and waits for each transfer to finish before reusing it. It does not require PSRAM or LVGL. A single task reads touch status and renders face changes. A failed UI startup is logged and leaves the network test running; it is not automatically retried.

The face change in local mode is direct feedback only. Enable the separate device-link mode to send touch events to the Pi and apply acknowledged backend commands. Local mode must not be mistaken for a server round trip.

## Driver references and attribution

- [M5Stack StackChan schematics and hardware](https://docs.m5stack.com/en/StackChan)
- [Espressif CoreS3 display and revision handling](https://github.com/espressif/esp-bsp/blob/master/bsp/m5stack_core_s3/src/bsp_display.c)
- [Espressif CoreS3 power and feature control](https://github.com/espressif/esp-bsp/blob/master/bsp/m5stack_core_s3/src/bsp_feature_en.c)
- [Espressif ILI9342E initialization table](https://github.com/espressif/esp-bsp/blob/master/bsp/m5stack_core_s3/priv_include/ili9342e_init_cmds.h)

The copied initialization table retains its upstream copyright and Apache-2.0 notice; the license text is included with the vendored LCD component. The register setup and board glue are based on the above official hardware references. Record AI coding assistance according to the course policy.
