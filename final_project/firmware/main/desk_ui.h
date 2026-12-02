#pragma once

#include "esp_err.h"
#include "driver/i2c_master.h"

// Touch is local in hardware-test mode, or forwarded to the Pi in device-link mode.
esp_err_t desk_ui_start(void);
esp_err_t desk_ui_set_face(const char *state);

// Reuse the already-initialized native head bus and power/reset controllers.
i2c_master_bus_handle_t desk_ui_i2c_bus(void);
esp_err_t desk_ui_prepare_audio(void);
esp_err_t desk_ui_prepare_camera(void);
