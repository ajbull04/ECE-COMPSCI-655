#pragma once
#include "sdkconfig.h"
// The StackChan's PSRAM holds the longer clip; I2S DMA still uses internal RAM.
// Retain the short bring-up mode for configurations without external RAM.
#if CONFIG_SPIRAM
#define DESK_RECORD_SECONDS 10
#else
#define DESK_RECORD_SECONDS 2
#endif
#define DESK_RECORD_RATE 16000
#define DESK_RECORD_SAMPLES (DESK_RECORD_RATE * DESK_RECORD_SECONDS)
