#pragma once

#include <stdbool.h>

void desk_network_start(void);
bool desk_network_connected(void);
void desk_network_retry(void);
bool desk_probe_pi(void);
