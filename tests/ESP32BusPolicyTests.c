#include <assert.h>
#include <stdio.h>
#include "../firmware/monitor-controller/read-probe/main/bus_policy.h"

int main(void)
{
    // Exhaustively check event precedence, including simultaneous completion
    // errors and the HAL's historically conflated arbitration/timeout case.
    for (unsigned flags = 0; flags < 16; ++flags) {
        bool arb = flags & 1, timeout = flags & 2, fifo = flags & 4, nack = flags & 8;
        probe_bus_result result = probe_event_error(arb, timeout, fifo, nack);
        if (arb) assert(result == BUS_ARBITRATION_LOST);
        else if (timeout) assert(result == BUS_TIMEOUT);
        else if (fifo) assert(result == BUS_FIFO_ERROR);
        else if (nack) assert(result == BUS_NACK);
        else assert(result == BUS_OK);
    }
    assert(probe_can_start(false, true, false, true, true, 500));
    assert(!probe_can_start(false, true, false, true, true, 499));
    assert(!probe_can_start(false, false, false, true, true, 10000));
    assert(!probe_can_start(true, true, false, true, true, 10000));
    assert(!probe_can_start(false, true, true, true, true, 10000));
    assert(!probe_can_start(false, true, false, false, true, 10000));
    assert(!probe_can_start(false, true, false, true, false, 10000));
    assert(probe_observed_sync(PROBE_SYNC_IDLE, true, false) == PROBE_SYNC_BUSY);
    assert(probe_observed_sync(PROBE_SYNC_IDLE, true, true) == PROBE_SYNC_UNKNOWN);
    assert(probe_observed_sync(PROBE_SYNC_BUSY, false, true) == PROBE_SYNC_IDLE);
    assert(probe_observed_sync(PROBE_SYNC_IDLE, false, false) == PROBE_SYNC_IDLE);
    assert(probe_observed_sync(PROBE_SYNC_BUSY, false, false) == PROBE_SYNC_BUSY);
    assert(!probe_idle_established(PROBE_SYNC_BUSY, 10000000));
    assert(!probe_idle_established(PROBE_SYNC_UNKNOWN, 4999));
    assert(probe_idle_established(PROBE_SYNC_UNKNOWN, 5000));
    assert(probe_idle_established(PROBE_SYNC_IDLE, 500));
    // Release policy: at least 20 ms after activity; never override START.
    assert(!probe_shared_can_start(PROBE_SYNC_IDLE,false,true,true,19999));
    assert(probe_shared_can_start(PROBE_SYNC_IDLE,false,true,true,20000));
    assert(!probe_shared_can_start(PROBE_SYNC_UNKNOWN,false,true,true,99999));
    assert(probe_shared_can_start(PROBE_SYNC_UNKNOWN,false,true,true,100000));
    assert(!probe_shared_can_start(PROBE_SYNC_BUSY,false,true,true,10000000));
    assert(!probe_shared_can_start(PROBE_SYNC_IDLE,true,true,true,10000000));
    assert(!probe_shared_can_start(PROBE_SYNC_IDLE,false,false,true,10000000));
    assert(!probe_shared_can_start(PROBE_SYNC_IDLE,false,true,false,10000000));
    // Captured dense PS5 traffic leaves only 11.27 ms between STOP and START.
    // The preferred gate must defer; fallback is bounded and STOP-dependent.
    assert(!probe_shared_can_start(PROBE_SYNC_IDLE,false,true,true,11266));
    assert(!probe_shared_dense_can_start(PROBE_SYNC_IDLE,false,true,true,5000,99999));
    assert(!probe_shared_dense_can_start(PROBE_SYNC_IDLE,false,true,true,4999,100000));
    assert(probe_shared_dense_can_start(PROBE_SYNC_IDLE,false,true,true,5000,100000));
    assert(!probe_shared_dense_can_start(PROBE_SYNC_BUSY,false,true,true,50000,1000000));
    assert(!probe_shared_dense_can_start(PROBE_SYNC_UNKNOWN,false,true,true,50000,1000000));
    assert(!probe_shared_dense_can_start(PROBE_SYNC_IDLE,true,true,true,50000,1000000));
    assert(!probe_shared_dense_can_start(PROBE_SYNC_IDLE,false,false,true,50000,1000000));
    assert(!probe_shared_dense_can_start(PROBE_SYNC_IDLE,false,true,false,50000,1000000));
    // A whole foreign transaction can occur while our task is preempted.
    // Both sampled levels are HIGH, but its latched events restart tBUF.
    int64_t since = probe_quiet_since(100, 10100, true, false, true, true);
    assert(since == 0);
    since = probe_quiet_since(since, 10105, false, false, true, true);
    assert(since == 10105);
    assert(!probe_can_start(false, true, false, true, true, 10110-since));
    assert(probe_can_start(false, true, false, true, true, 10605-since));
    assert(probe_quiet_since(since, 10610, false, true, true, true) == 0);
    assert(probe_quiet_since(since, 10610, false, false, false, true) == 0);
    assert(probe_quiet_since(since, 10610, false, false, true, false) == 0);
    assert(probe_quiet_since(since, 10610, false, false, true, true) == since);
    // NACK handling observes the automatic STOP; errors outrank completion.
    for (unsigned flags=0; flags<16; ++flags) {
        bool arb=flags&1, timeout=flags&2, fifo=flags&4, stop=flags&8;
        probe_bus_result r=probe_nack_completion(arb,timeout,fifo,stop);
        assert(r==(arb?BUS_ARBITRATION_LOST:timeout?BUS_TIMEOUT:fifo?BUS_FIFO_ERROR:stop?BUS_NACK:BUS_BUSY));
    }
    // An ordered foreign START -> transfer -> STOP grants only a short window.
    probe_access_gate gate = {0};
    assert(probe_access_sample(&gate,100,true,false,true,true,false,PROBE_SYNC_BUSY)==PROBE_ACCESS_WAIT);
    for(int64_t t=105;t<600;t+=5)
        assert(probe_access_sample(&gate,t,false,false,true,false,true,PROBE_SYNC_BUSY)==PROBE_ACCESS_WAIT);
    assert(probe_access_sample(&gate,600,false,true,false,true,true,PROBE_SYNC_IDLE)==PROBE_ACCESS_WAIT);
    assert(probe_access_sample(&gate,605,false,false,false,true,true,PROBE_SYNC_IDLE)==PROBE_ACCESS_WAIT);
    assert(probe_access_sample(&gate,624,false,false,false,true,true,PROBE_SYNC_IDLE)==PROBE_ACCESS_WAIT);
    assert(probe_access_sample(&gate,625,false,false,false,true,true,PROBE_SYNC_IDLE)==PROBE_ACCESS_FRESH_STOP);
    for(int64_t t=630;t<=800;t+=5)
        assert(probe_access_sample(&gate,t,false,false,false,true,true,PROBE_SYNC_IDLE)==PROBE_ACCESS_FRESH_STOP);
    assert(probe_access_sample(&gate,805,false,false,false,true,true,PROBE_SYNC_IDLE)==PROBE_ACCESS_WAIT);
    // A new START cancels the old grant even if both lines later read HIGH.
    assert(probe_access_sample(&gate,810,true,false,true,true,false,PROBE_SYNC_BUSY)==PROBE_ACCESS_WAIT);
    assert(probe_access_sample(&gate,815,false,false,true,true,true,PROBE_SYNC_BUSY)==PROBE_ACCESS_WAIT);
    assert(probe_access_sample(&gate,200000,false,false,true,true,true,PROBE_SYNC_BUSY)==PROBE_ACCESS_WAIT);
    // A delayed STOP flag after preemption is not a fresh timestamp.
    gate=(probe_access_gate){.sampled_at=100,.busy_seen=true};
    assert(probe_access_sample(&gate,10000,false,true,false,true,true,PROBE_SYNC_IDLE)==PROBE_ACCESS_WAIT);
    assert(gate.stop_at==0);
    assert(probe_access_sample(&gate,10005,false,false,false,true,true,PROBE_SYNC_IDLE)==PROBE_ACCESS_WAIT);
    assert(probe_access_sample(&gate,10030,false,false,false,true,true,PROBE_SYNC_IDLE)==PROBE_ACCESS_WAIT);
    // Nor can two coalesced events establish an ordered STOP.
    gate=(probe_access_gate){.sampled_at=100,.busy_seen=true};
    assert(probe_access_sample(&gate,105,true,true,false,true,true,PROBE_SYNC_UNKNOWN)==PROBE_ACCESS_WAIT);
    assert(gate.stop_at==0);
    // Silent-bus access remains possible with task switches, but not before
    // 100 ms. A latched whole transaction restarts that interval.
    gate=(probe_access_gate){0};
    assert(probe_access_sample(&gate,100,false,false,false,true,true,PROBE_SYNC_UNKNOWN)==PROBE_ACCESS_WAIT);
    assert(probe_access_sample(&gate,100099,false,false,false,true,true,PROBE_SYNC_UNKNOWN)==PROBE_ACCESS_WAIT);
    assert(probe_access_sample(&gate,100100,false,false,false,true,true,PROBE_SYNC_UNKNOWN)==PROBE_ACCESS_SILENT);
    assert(probe_access_sample(&gate,100105,true,true,false,true,true,PROBE_SYNC_UNKNOWN)==PROBE_ACCESS_WAIT);
    assert(probe_access_sample(&gate,100110,false,false,false,true,true,PROBE_SYNC_UNKNOWN)==PROBE_ACCESS_WAIT);
    assert(probe_access_sample(&gate,100150,false,false,false,true,true,PROBE_SYNC_UNKNOWN)==PROBE_ACCESS_WAIT);
    // Guarded control rejects quiet time measured only from HTTP arrival.
    gate=(probe_access_gate){0};
    assert(!probe_guarded_sample(&gate,1,false,false,false,true,true,PROBE_SYNC_UNKNOWN));
    assert(!probe_guarded_sample(&gate,2500000,false,false,false,true,true,PROBE_SYNC_UNKNOWN));
    gate=(probe_access_gate){0};
    assert(!probe_guarded_sample(&gate,100,true,false,true,true,false,PROBE_SYNC_BUSY));
    assert(!probe_guarded_sample(&gate,105,false,false,false,false,true,PROBE_SYNC_BUSY));
    assert(gate.busy_seen);
    assert(!probe_guarded_sample(&gate,110,false,true,false,true,true,PROBE_SYNC_IDLE));
    assert(!probe_guarded_sample(&gate,110+PROBE_GUARDED_IDLE_US-1,false,false,false,true,true,PROBE_SYNC_IDLE));
    assert(probe_guarded_sample(&gate,110+PROBE_GUARDED_IDLE_US,false,false,false,true,true,PROBE_SYNC_IDLE));
    assert(probe_guarded_sample(&gate,110+PROBE_GUARDED_WINDOW_US,false,false,false,true,true,PROBE_SYNC_IDLE));
    assert(!probe_guarded_sample(&gate,111+PROBE_GUARDED_WINDOW_US,false,false,false,true,true,PROBE_SYNC_IDLE));
    // A new burst cancels a grant; no timestamp from coalesced/delayed flags.
    gate=(probe_access_gate){.sampled_at=100,.stop_at=90};
    assert(!probe_guarded_sample(&gate,105,true,false,true,true,false,PROBE_SYNC_BUSY));
    assert(!probe_guarded_sample(&gate,110,false,true,false,true,true,PROBE_SYNC_IDLE));
    assert(!probe_guarded_sample(&gate,115,true,true,false,true,true,PROBE_SYNC_UNKNOWN));
    assert(gate.stop_at==0);
    gate=(probe_access_gate){.sampled_at=100,.busy_seen=true};
    assert(!probe_guarded_sample(&gate,10000,false,true,false,true,true,PROBE_SYNC_IDLE));
    assert(gate.stop_at==0);
    puts("ESP32 bus event/idle/access-window policy passed (does not simulate electrical arbitration)");
}
