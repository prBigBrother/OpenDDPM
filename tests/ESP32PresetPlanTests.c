#include "../firmware/monitor-controller/protocol/preset_plan.h"
#include "../firmware/monitor-controller/protocol/preset_confirmation.h"
#include <assert.h>
#include <stdio.h>
int main(void) {
    const int modes[] = {0, 0x24, 0x2a, 0x29, 0x21, 0x22}, inputs[] = {15,17,25};
    unsigned checked = 0;
    for (unsigned a=0;a<6;a++) for(unsigned b=0;b<3;b++) for(unsigned c=0;c<3;c++)
    for (unsigned d=0;d<6;d++) for(unsigned e=0;e<3;e++) for(unsigned f=0;f<3;f++) {
        monitor_state s={modes[a],inputs[b],inputs[c]}, t={modes[d],inputs[e],inputs[f]};
        if (!preset_state_valid(s) || !preset_state_valid(t)) continue;
        preset_write out[4]; size_t n=preset_plan(s,t,out); assert(n<=4);
        if (preset_state_matches(s,t)) assert(n==0);
        for(size_t i=0;i<n;i++) {
            if(out[i].code==0xe9) s.layout=out[i].value;
            else if(out[i].code==0x60) { if(s.secondary==out[i].value)s.secondary=s.main; s.main=out[i].value; }
            else { assert(out[i].code==0xe8 && s.main!=out[i].value); s.secondary=out[i].value; }
        }
        assert(preset_state_matches(s,t)); checked++;
    }
    preset_write out[4]; assert(preset_plan((monitor_state){0,15,17},(monitor_state){0x24,15,15},out)==SIZE_MAX);
    preset_confirmation confirmation={0};
    assert(!preset_confirm(&confirmation,true,1000000));
    assert(!preset_confirm(&confirmation,true,1100000)); // Two fast snapshots are insufficient.
    assert(!preset_confirm(&confirmation,false,1200000)); // Intermediate input / failed read resets it.
    assert(!preset_confirm(&confirmation,true,1300000));
    assert(!preset_confirm(&confirmation,true,1499999));
    assert(preset_confirm(&confirmation,true,1500000));
    assert(!preset_confirm(&confirmation,false,1600000));
    assert(!preset_confirm(&confirmation,true,2000000));
    assert(preset_confirm(&confirmation,true,2300000));
    printf("PASS: %u autonomous preset transitions, swaps, no-ops and invalid targets\n",checked);
}
