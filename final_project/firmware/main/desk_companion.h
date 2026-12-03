#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "cJSON.h"
#include "esp_err.h"

esp_err_t desk_companion_start(void);
void desk_companion_event(const char *name);
void desk_companion_cue(const char *expression);
void desk_companion_interrupt(void);
void desk_companion_touch(bool pressed);
void desk_companion_tap(void);
void desk_companion_context(const cJSON *context, int64_t request_ms);
int desk_companion_payload(char *buffer, size_t capacity, uint32_t *last_event);
void desk_companion_ack_events(uint32_t last_event);
void desk_companion_nfc(void);
unsigned desk_companion_generation(void);
