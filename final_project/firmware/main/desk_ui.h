#pragma once

#include <stdbool.h>
#include "esp_err.h"
#include "driver/i2c_master.h"

// Touch is local in hardware-test mode, or forwarded to the Pi in device-link mode.
esp_err_t desk_ui_start(void);
esp_err_t desk_ui_set_face(const char *state);

// Reuse the already-initialized native head bus and power/reset controllers.
i2c_master_bus_handle_t desk_ui_i2c_bus(void);
esp_err_t desk_ui_prepare_audio(void);
esp_err_t desk_ui_prepare_camera(bool cycle_camera_supply);
// Read-only power-control diagnostics; not a voltage or servo-position sensor.
esp_err_t desk_ui_log_port_power(void);
// Enable the shared Grove/MBUS output for the external servo. No PWM motion.
esp_err_t desk_ui_enable_port_power(void);
// Local PIR visual feedback, only while idle; never starts audio capture.
esp_err_t desk_ui_presence_tick(bool motion, bool arrival, unsigned idle_seconds);
const char *desk_ui_activity(void);
void desk_ui_note_interaction(void);
esp_err_t desk_ui_expression(const char *expression, unsigned phase);
esp_err_t desk_ui_set_focusing(bool focusing);
