#pragma once
#include <stdbool.h>
#include <stdint.h>

// Pure, monotonic-time policy, shared by firmware and host tests. A PIR detects
// motion, not identity or continued occupancy by a person sitting still.
typedef struct {
    uint64_t started, candidate_since, quiet_since, last_wake;
    uint64_t warmup_ms, cooldown_ms;
    bool candidate, motion, ready, armed, woke;
} desk_presence_policy_t;

static inline void desk_presence_policy_init(desk_presence_policy_t *p,
        uint64_t now, bool raw, uint64_t warmup_ms, uint64_t cooldown_ms)
{
    *p = (desk_presence_policy_t){.started = now, .candidate_since = now,
        .quiet_since = now, .candidate = raw, .warmup_ms = warmup_ms,
        .cooldown_ms = cooldown_ms};
}

static inline bool desk_presence_policy_step(desk_presence_policy_t *p,
        uint64_t now, bool raw)
{
    if (!p->ready) {
        if (now - p->started < p->warmup_ms) return false;
        p->ready = true;
        p->candidate = p->motion = raw;
        p->candidate_since = p->quiet_since = now;
        return false; // Ignore power-on high; require quiet, then fresh motion.
    }
    if (raw != p->candidate) {
        p->candidate = raw;
        p->candidate_since = now;
    }
    bool wake = false;
    if (p->candidate != p->motion && now - p->candidate_since >= 300) {
        p->motion = p->candidate;
        if (!p->motion) p->quiet_since = now;
        else {
            wake = p->armed && (!p->woke || now - p->last_wake >= p->cooldown_ms);
            p->armed = false;
            if (wake) { p->woke = true; p->last_wake = now; }
        }
    }
    if (!p->motion && !p->candidate && now - p->quiet_since >= 2000 &&
        (!p->woke || now - p->last_wake >= p->cooldown_ms)) p->armed = true;
    return wake;
}
