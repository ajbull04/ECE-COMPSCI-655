#ifndef PIN_CONFIG_H
#define PIN_CONFIG_H

/**
 * @file pin_config.h
 * @brief Pin configuration for Lab 6 (ESP32-S3-BOX-3 on the ESP32-S3-BOX-3-DOCK)
 */

// External push button between 3V3 and GPIO40 (header J2): active high,
// enable the internal pull-down resistor
#define BUTTON_PIN0 40

// Built-in BOOT button of the ESP32-S3-BOX-3: active low
#define BOOT_BUTTON_PIN 0

#endif // PIN_CONFIG_H
