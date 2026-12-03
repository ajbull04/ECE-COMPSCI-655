#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>
// Parse a complete checksum-valid SCSCL status reply, including short error
// replies without the data requested by a READ. 0=incomplete/unmatched,
// 1=success, -1=servo-reported error. Never inspect bytes outside the buffer.
static inline int desk_head_reply(const uint8_t *data,size_t used,uint8_t id,
        size_t expected,uint8_t *out,uint8_t *status)
{
    for(size_t i=0;i+6<=used;i++) {
        if(data[i]!=255 || data[i+1]!=255 || data[i+2]!=id) continue;
        size_t length=data[i+3];
        if(length<2 || length+4>used-i) continue;
        uint8_t checksum=0;
        for(size_t j=i+2;j<i+length+4;j++) checksum+=data[j];
        if(checksum!=255) continue;
        *status=data[i+4];
        if(*status) return -1;
        if(length!=expected+2) continue;
        if(expected) memcpy(out,data+i+5,expected);
        return 1;
    }
    return 0;
}
