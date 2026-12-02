#pragma once

#include <stdbool.h>
#include "esp_err.h"

esp_err_t desk_alarm_start(void);
// Called by the audio worker after the physical playback attempt.
void desk_alarm_complete(bool played);
