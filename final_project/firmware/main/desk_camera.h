#pragma once
#include <stdbool.h>
#include "esp_err.h"

bool desk_camera_enabled(void);
esp_err_t desk_camera_upload(const char *command_id);
