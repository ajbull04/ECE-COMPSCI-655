#include <assert.h>
#include "presence_policy.h"

int main(void)
{
    desk_presence_policy_t p;
    desk_presence_policy_init(&p, 0, true, 30000, 30000);
    assert(!desk_presence_policy_step(&p, 29999, true));
    assert(!p.ready);
    assert(!desk_presence_policy_step(&p, 30000, true));
    assert(p.ready && p.motion && !p.armed);
    assert(!desk_presence_policy_step(&p, 60000, true)); // Boot high never wakes.
    assert(!desk_presence_policy_step(&p, 60100, false));
    assert(!desk_presence_policy_step(&p, 60400, false));
    assert(!p.motion && !p.armed);
    assert(!desk_presence_policy_step(&p, 62400, false));
    assert(p.armed);
    assert(!desk_presence_policy_step(&p, 62500, true));
    assert(!desk_presence_policy_step(&p, 62600, false)); // Reject short pulse.
    assert(!desk_presence_policy_step(&p, 63000, true));
    assert(!desk_presence_policy_step(&p, 63299, true));
    assert(desk_presence_policy_step(&p, 63300, true));
    assert(p.motion && !p.armed);
    assert(!desk_presence_policy_step(&p, 100000, true)); // Held high isn't arrival spam.
    assert(!desk_presence_policy_step(&p, 100100, false));
    assert(!desk_presence_policy_step(&p, 100400, false));
    assert(!desk_presence_policy_step(&p, 102400, false));
    assert(p.armed);
    assert(!desk_presence_policy_step(&p, 102500, true));
    assert(desk_presence_policy_step(&p, 102800, true)); // Quiet, fresh motion re-arms.
    assert(!desk_presence_policy_step(&p, 103000, false));
    assert(!desk_presence_policy_step(&p, 103300, false));
    assert(!desk_presence_policy_step(&p, 105300, false));
    assert(!p.armed); // Still in cooldown.
    assert(!desk_presence_policy_step(&p, 105400, true));
    assert(!desk_presence_policy_step(&p, 105700, true));
    assert(!desk_presence_policy_step(&p, 140000, true)); // No delayed wake for old motion.
    assert(!desk_presence_policy_step(&p, 140100, false));
    assert(!desk_presence_policy_step(&p, 140400, false));
    assert(!desk_presence_policy_step(&p, 142400, false));
    assert(p.armed);
    assert(!desk_presence_policy_step(&p, 142500, true));
    assert(desk_presence_policy_step(&p, 142800, true));
    return 0;
}
