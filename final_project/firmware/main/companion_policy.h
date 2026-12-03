#pragma once
#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint32_t minimum_ms,maximum_ms,gesture_gap_ms,repeat_guard_ms,engagement_age_ms;
    unsigned chance_percent;
} desk_cadence_t;

static inline desk_cadence_t desk_companion_cadence(unsigned level)
{
    if(level==2) return (desk_cadence_t){8000,15000,8000,10000,2000,100};
    if(level==1) return (desk_cadence_t){30000,60000,20000,60000,5000,75};
    return (desk_cadence_t){90000,240000,180000,300000,10000,25};
}

typedef struct { bool held; unsigned quiet_samples; } desk_tag_gate_t;
// Initialize held=true: an old tag left on the reader at boot isn't a new tap.
static inline bool desk_tag_gate_step(desk_tag_gate_t *gate,bool present)
{
    if(present) {
        gate->quiet_samples=0;
        if(gate->held) return false;
        gate->held=true;
        return true;
    }
    if(gate->quiet_samples<4) gate->quiet_samples++;
    if(gate->quiet_samples>=4) gate->held=false;
    return false;
}

// Shared host-testable bounds for decorative head poses. Targets are relative
// to measured current position, never an assumed center or an old queued pose.
static inline bool desk_gesture_targets(const int zero[2],const int base[2],
        int yaw_offset,int pitch_offset,int target[2])
{
    if(yaw_offset < -12 || yaw_offset > 12 || pitch_offset < -5 || pitch_offset > 5) return false;
    for(int i=0;i<2;i++) if(zero[i]<0||zero[i]>1000) return false;
    int minimum[]={zero[0]-75*16/5,zero[1]+5*16/5};
    int maximum[]={zero[0]+75*16/5,zero[1]+35*16/5};
    for(int i=0;i<2;i++) {
        if(zero[i]<0||zero[i]>1000||base[i]<0||base[i]>1000||base[i]<minimum[i]||base[i]>maximum[i]) return false;
        int value=base[i]+(i?pitch_offset:yaw_offset)*16/5;
        if(value<minimum[i]) value=minimum[i];
        if(value>maximum[i]) value=maximum[i];
        if(value<0||value>1000) return false;
        target[i]=value;
    }
    return true;
}
