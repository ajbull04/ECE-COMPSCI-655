#pragma once

#include <stdbool.h>
#include "esp_err.h"

// One worker owns microphone capture, reply playback, and alarm playback.
esp_err_t desk_audio_start(void);
void desk_audio_touch(bool pressed);
bool desk_audio_idle(void);
bool desk_audio_request_alarm(void);
