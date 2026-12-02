#pragma once
#include <stdbool.h>
#include "esp_err.h"
esp_err_t desk_head_start(void);
bool desk_head_enabled(void);
esp_err_t desk_head_move(int yaw, int pitch);
