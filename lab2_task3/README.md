# Lab 2 Task 3: Button-triggered temperature reader

Press the push button to sample the TMP36 and replace the LCD contents with
`Temp: {value} °F` (one decimal place). The reading stays on screen until the
next press. No periodic sampling is used in this task.

## Wiring

- TMP36 supply: 3.3 V; ground: common board GND.
- TMP36 output: GPIO 1 (ADC1 channel 0, selected explicitly in `main.c`).
- Push button: GPIO 40 (`BUTTON_PIN0`) to GND; use an external pull-up for this wiring; the internal pulls are disabled.
- LCD: existing ESP32-S3-BOX-3 configuration.

Check the TMP36 package pin orientation against its datasheet before powering
it. The ADC configuration follows the lab example: ADC1 channel 0 maps to GPIO 1
on ESP32-S3. `ANALOG_TEMP_PIN` is not used by this implementation.

## Implementation

The GPIO interrupt debounces events for 200 ms and sets an atomic flag.
The main loop checks and clears the flag every 10 ms, reads the ADC, and
updates the LCD under the LVGL port lock. Multiple events before the flag
is consumed become one request. No ADC or display calls run inside the ISR.

The button configuration uses a rising-edge interrupt with internal pulls
disabled. Its idle level must be established by the external circuit.

The conversion follows the lab's uncalibrated approximation:

```
millivolts = raw * 3600.0 / 4095.0
celsius = (millivolts - 500.0) / 10.0
fahrenheit = celsius * 9.0 / 5.0 + 32.0
```

This is the lab's voltage assumption, not a calibrated ADC measurement.

## Build and check

From an ESP-IDF terminal in `lab2_task3`:

```
idf.py build
idf.py -p PORT flash monitor
```

1. On startup, the LCD prompts you to press the button.
2. Press once: the prompt is replaced by one Fahrenheit reading.
3. Hold the button: the reading should not repeatedly update.
4. Warm the sensor with your hand, release and press again: a new reading
   replaces the previous one. Serial output includes raw ADC and voltage values.
5. Leave the button alone: the displayed reading remains unchanged.

A successful build does not verify the physical wiring or sensor accuracy.
