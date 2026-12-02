# Lab 2 Task 4: Timer-based temperature logger

The existing LCD initialization is retained. The ADC uses the oneshot driver,
ADC2 channel 1 (GPIO 12), matching the Task 3 sensor connection.

A periodic ESP timer requests a reading every second. The main loop reads the
TMP36 and appends `Temp #1: 77.0 °F` (with the measured value). The oldest line
is removed when the display fills, so the newest reading is always last.
The visible line count is calculated from the display height and font spacing.

GPIO 40 has a debounced rising-edge interrupt with internal pulls disabled.
Use the external button circuit from Task 3. A rising edge must correspond to
pressing the button for press-to-reset behavior; an active-low button will
instead reset on release. The ISR sets an atomic reset flag; the main loop
clears the display and resets the counter so the next timer reading is #1.
The timer continues its one-second cadence across resets.

The conversion uses the lab's approximation:
`mV = raw * 3600 / 4095`, `C = (mV - 500) / 10`, `F = C * 9 / 5 + 32`.
The `ANALOG_TEMP_PIN` macro is not used: the ADC selection explicitly reads
GPIO 12. Sensor wiring or low raw readings must be resolved on the hardware;
this program does not compensate for them.

## Build and test

From an ESP-IDF terminal in this directory:

```
idf.py build
idf.py -p PORT flash monitor
```

- After one second, verify reading #1 appears, followed by one new line a second.
- Wait until the screen fills; verify old readings disappear at the top.
- Trigger the button's rising edge; verify the screen clears and the next
  reading starts at #1.
- Warm the sensor and verify subsequent readings change.
- Test resets both before the first reading and after the display fills.

Physical sensor accuracy, wiring, display layout, and button operation require
verification on the board.
