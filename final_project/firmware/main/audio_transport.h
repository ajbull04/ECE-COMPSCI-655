#pragma once

#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

// Send a bounded mono PCM clip to the Pi and replace it with the verified echo.
esp_err_t desk_audio_echo(int16_t *pcm, size_t samples);

// Reply PCM is 24 kHz mono. Deliver small chunks directly to the speaker.
typedef esp_err_t (*desk_audio_begin_fn)(void);
typedef esp_err_t (*desk_audio_write_fn)(const int16_t *pcm, size_t samples);
esp_err_t desk_audio_assistant(const int16_t *pcm, size_t samples,
                              desk_audio_begin_fn begin, desk_audio_write_fn write);
