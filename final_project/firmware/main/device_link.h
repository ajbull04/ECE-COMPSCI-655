#pragma once

#include <stdbool.h>
#include "esp_err.h"

esp_err_t desk_link_start(void);
void desk_link_touch(bool pressed);
