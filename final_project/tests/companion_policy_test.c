#include <assert.h>
#include <limits.h>
#include "companion_policy.h"
#include "head_policy.h"
int main(void)
{
    desk_cadence_t normal=desk_companion_cadence(0), lively=desk_companion_cadence(1), demo=desk_companion_cadence(2);
    assert(normal.minimum_ms==90000&&normal.maximum_ms==240000&&normal.chance_percent==25);
    assert(lively.minimum_ms==30000&&lively.maximum_ms==60000&&lively.chance_percent==75);
    assert(demo.minimum_ms==8000&&demo.maximum_ms==15000&&demo.chance_percent==100);
    assert(demo.gesture_gap_ms>=8000&&demo.repeat_guard_ms>=10000);
    assert(desk_companion_cadence(99).minimum_ms==normal.minimum_ms);
    desk_tag_gate_t gate={.held=true};
    assert(!desk_tag_gate_step(&gate,true)); // Boot-held card never starts a late session.
    for(int i=0;i<3;i++) assert(!desk_tag_gate_step(&gate,false));
    assert(!desk_tag_gate_step(&gate,true)); // Brief disappearance is not a new tap.
    for(int i=0;i<4;i++) assert(!desk_tag_gate_step(&gate,false));
    assert(desk_tag_gate_step(&gate,true));
    assert(!desk_tag_gate_step(&gate,true));
    for(int i=0;i<4;i++) assert(!desk_tag_gate_step(&gate,false));
    assert(desk_tag_gate_step(&gate,true));
    int zero[]={460,620},base[]={380,684},target[2];
    assert(desk_gesture_targets(zero,base,5,3,target));
    assert(target[0]==396 && target[1]==693); // Relative, not recentered.
    int edge[]={700,732};
    assert(desk_gesture_targets(zero,edge,5,5,target));
    assert(target[0]==700 && target[1]==732); // Clamp to pre-existing absolute limits.
    assert(!desk_gesture_targets(zero,base,6,0,target));
    assert(!desk_gesture_targets(zero,base,INT_MIN,0,target));
    int invalid[]={701,684};
    assert(!desk_gesture_targets(zero,invalid,0,1,target));
    int invalid_pitch[]={460,620};
    assert(!desk_gesture_targets(zero,invalid_pitch,0,1,target));
    int bad_zero[]={1100,620};
    assert(!desk_gesture_targets(bad_zero,base,0,1,target));
    int left[]={220,668},right[]={700,668};
    assert(desk_head_travel_ms(left,right)==7500);
    assert(desk_head_waypoint(220,700,3750,7500)==460);
    assert(desk_head_waypoint(700,220,3750,7500)==460);
    assert(desk_head_waypoint(220,700,8000,7500)==700);
    assert(desk_head_travel_ms(left,left)==400);
    int previous=220;
    for(unsigned ms=0;ms<=7500;ms+=20) {
        int p=desk_head_waypoint(220,700,ms,7500);
        assert(p>=previous && p<=700 && p-previous<=2); previous=p;
    }
    return 0;
}
