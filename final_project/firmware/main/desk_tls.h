#pragma once

#include <stdbool.h>

void desk_tls_init_clock(void);
void desk_tls_start_time_sync(void);
const char *desk_tls_certificate(void);
bool desk_tls_clock_ready(void);
