#pragma once

#include <stdbool.h>
#include "esp_err.h"

esp_err_t desk_lamp_start(void);
bool desk_lamp_enabled(void);
bool desk_lamp_calibrated(void);
esp_err_t desk_lamp_test(int angle);
esp_err_t desk_lamp_set(bool on);
