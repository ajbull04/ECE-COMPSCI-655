# UART Bridge

Turns a second ESP32-S3-BOX-3 (mounted on its own ESP32-S3-BOX-3-DOCK) into a
USB-to-UART adapter. Use it to read the UART0 console of a board whose USB port
is used by the USB camera.

## Wiring

Use header J5 on both DOCKs:

| Target board (camera) | Bridge board |
| --- | --- |
| `GPIO43` (U0TXD) | `GPIO11` |
| `GPIO44` (U0RXD) | `GPIO12` |
| `GND` | `GND` |

Do not connect the `3V3` pins. Each board is powered by its own USB port.

## Flash the Bridge

Connect the USB-C port of the bridge board to your computer, then run from this folder:

```bash
idf.py set-target esp32s3
idf.py -p <BRIDGE_PORT> flash
```

## Read the Logs of the Target

Run this from the folder of the target's project (e.g., `lab6_task1`), so that crash
backtraces are decoded with the target's firmware:

```bash
idf.py -p <BRIDGE_PORT> monitor --no-reset
```

`--no-reset` keeps the monitor from resetting the bridge when it opens the port. The bridge
runs at a fixed 115200 baud, which is the default console baud rate of ESP-IDF.

## Flash the Target through the Bridge (Optional)

The bridge is bidirectional, so you can also flash the target without moving the cable or
unplugging the camera. It is slow, though (115200 baud).

1. Put the target into download mode: hold **BOOT**, press and release **RESET**, then release **BOOT**.
2. Build the target's project, then run from its `build` folder:

   ```bash
   python -m esptool --chip esp32s3 -p <BRIDGE_PORT> -b 115200 \
       --before no_reset --after no_reset write_flash "@flash_args"
   ```

3. Press **RESET** on the target to run the new firmware.

`-b 115200` must stay at 115200, because the bridge cannot follow a baud rate change.
`--before no_reset` is required, because the bridge has no connection to the RESET and BOOT
pins of the target; the default reset sequence would reset the bridge instead.
