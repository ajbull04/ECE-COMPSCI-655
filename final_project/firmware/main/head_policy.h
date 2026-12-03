#pragma once
#include <stdint.h>
#include <stdlib.h>
// 64 encoder ticks/s = approximately 20 degrees/s, both axes coordinated.
static inline unsigned desk_head_travel_ms(const int start[2], const int end[2]) {
    unsigned a=abs(end[0]-start[0]), b=abs(end[1]-start[1]);
    unsigned ms=((a>b?a:b)*1000+63)/64;
    return ms<400?400:ms;
}
static inline int desk_head_waypoint(int start,int end,unsigned elapsed,unsigned duration) {
    if(elapsed>=duration) return end;
    return start+(int)((int64_t)(end-start)*elapsed/duration);
}
