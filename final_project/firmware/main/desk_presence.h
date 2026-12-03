#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
esp_err_t desk_presence_start(void);

typedef struct {
    const char *state; // disabled, warming_up, ready, error
    bool motion;
    int64_t last_motion_age_ms; // -1 until a post-warmup motion sample exists
} desk_presence_snapshot_t;

desk_presence_snapshot_t desk_presence_snapshot(void);
