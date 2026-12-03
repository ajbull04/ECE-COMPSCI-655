#pragma once
#include <stdbool.h>
#include "esp_err.h"
esp_err_t desk_head_start(void);
bool desk_head_enabled(void);
bool desk_head_busy(void);
void desk_head_interrupt(void);
esp_err_t desk_head_look(int offset, unsigned generation);
esp_err_t desk_head_move(int yaw, int pitch);
void desk_head_cancel_gesture(void);
unsigned desk_head_gesture_generation(void);
esp_err_t desk_head_gesture(int yaw_offset, int pitch_offset, unsigned generation);
