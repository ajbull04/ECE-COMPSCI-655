#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

// One worker owns microphone capture, reply playback, and alarm playback.
esp_err_t desk_audio_start(void);
void desk_audio_touch(bool pressed);
bool desk_audio_idle(void);
bool desk_audio_request_alarm(bool focus_complete);
bool desk_audio_request_comment(int16_t *pcm, size_t samples, unsigned generation);
void desk_audio_cancel_comment(void);
bool desk_audio_comment_active(void);
