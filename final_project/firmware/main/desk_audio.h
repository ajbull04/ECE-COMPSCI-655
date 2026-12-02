#pragma once

#include <stdbool.h>
#include "esp_err.h"

// Temporary local-only microphone and speaker bring-up. No network audio yet.
esp_err_t desk_audio_start(void);
void desk_audio_touch(bool pressed);
