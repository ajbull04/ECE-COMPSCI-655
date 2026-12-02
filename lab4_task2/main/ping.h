#ifndef __ping_h__
#define __ping_h__

#include "ping/ping_sock.h"
#include <stdbool.h>
#include <stdint.h>

void display_ping_result(const char *target_ip, uint32_t delay_ms, bool replied);
int do_ping_cmd(char *target_host, uint32_t interval_ms);

#endif /* __ping_h__ */
