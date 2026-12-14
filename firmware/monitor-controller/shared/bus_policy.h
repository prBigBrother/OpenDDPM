#pragma once
#include "shared_bus.h"

// Hardware event precedence must never convert arbitration loss into success,
// NACK recovery, or timeout recovery when multiple flags arrive together.
static inline probe_bus_result probe_event_error(bool arbitration, bool timeout,
                                                 bool fifo_error, bool nack)
{
    if (arbitration) return BUS_ARBITRATION_LOST;
    if (timeout) return BUS_TIMEOUT;
    if (fifo_error) return BUS_FIFO_ERROR;
    if (nack) return BUS_NACK;
    return BUS_OK;
}

static inline bool probe_can_start(bool fault, bool saw_stop, bool busy,
                                   bool scl, bool sda, int64_t quiet_us)
{
    return !fault && saw_stop && !busy && scl && sda && quiet_us >= 500;
}

typedef enum { PROBE_SYNC_UNKNOWN, PROBE_SYNC_BUSY, PROBE_SYNC_IDLE } probe_sync_state;

// A START/STOP may occur entirely between two samples (e.g. preemption).
// HIGH at both samples does not then mean that the bus stayed idle throughout.
static inline int64_t probe_quiet_since(int64_t previous, int64_t now,
                                      bool activity, bool busy, bool scl, bool sda)
{
    if (activity || busy || !scl || !sda) return 0;
    return previous ? previous : now;
}

// ACK checking already generates STOP in hardware on NACK (C3 TRM 28.4.9).
// BUS_BUSY here means wait for that STOP, never start a second STOP command.
static inline probe_bus_result probe_nack_completion(bool arbitration, bool timeout,
                                                     bool fifo_error, bool stop)
{
    probe_bus_result error = probe_event_error(arbitration, timeout, fifo_error, false);
    return error != BUS_OK ? error : stop ? BUS_NACK : BUS_BUSY;
}

static inline probe_sync_state probe_observed_sync(probe_sync_state previous, bool start, bool stop)
{
    if (start && stop) return PROBE_SYNC_UNKNOWN;
    if (start) return PROBE_SYNC_BUSY;
    if (stop) return PROBE_SYNC_IDLE;
    return previous;
}

static inline bool probe_idle_established(probe_sync_state state, int64_t quiet_us)
{
    // Unknown at attachment/coalesced events can synchronize on a long quiet
    // HIGH interval. A known START without STOP must never be overridden.
    // This practical attachment heuristic does not prove compatibility with
    // an external controller paused HIGH indefinitely; waveform tests remain.
    return state == PROBE_SYNC_IDLE || (state == PROBE_SYNC_UNKNOWN && quiet_us >= 5000);
}

// Production admission for every address/direction, including EDID and SET.
// Repeated transfers do not need to wait for a new PS5 poll. They must each
// observe uninterrupted quiet; a latched START/STOP restarts that interval.
// UNKNOWN at attachment needs longer observation, and a known unfinished
// foreign START is never overridden by elapsed quiet time.
enum { PROBE_SHARED_QUIET_US = 20000, PROBE_ATTACH_QUIET_US = 100000 };
static inline bool probe_shared_can_start(probe_sync_state sync, bool busy,
        bool scl, bool sda, int64_t quiet_us)
{
    if (busy || !scl || !sda || sync == PROBE_SYNC_BUSY) return false;
    return quiet_us >= (sync == PROBE_SYNC_IDLE ? PROBE_SHARED_QUIET_US : PROBE_ATTACH_QUIET_US);
}

// Dense-source fallback: the captured PS5 stream has at most 11.27 ms idle.
// Prefer 20 ms for 100 ms first, then accept 5 ms only with established STOP.
// Never infer completion from LOW/HIGH time when a START remains unfinished.
enum { PROBE_DENSE_WAIT_US = 100000, PROBE_DENSE_QUIET_US = 5000 };
static inline bool probe_shared_dense_can_start(probe_sync_state sync, bool busy,
        bool scl, bool sda, int64_t quiet_us, int64_t waited_us)
{
    return sync == PROBE_SYNC_IDLE && !busy && scl && sda &&
        waited_us >= PROBE_DENSE_WAIT_US && quiet_us >= PROBE_DENSE_QUIET_US;
}

// Experimental scheduling, not a multi-controller correctness guarantee.
// A fresh STOP is useful only if observed without a long sampling gap. Stale
// interrupt flags must not manufacture a new access window after preemption.
enum { PROBE_STOP_GUARD_US = 20, PROBE_STOP_WINDOW_US = 200,
       PROBE_MAX_SAMPLE_GAP_US = 50, PROBE_SILENT_BUS_US = 100000 };
typedef enum { PROBE_ACCESS_WAIT, PROBE_ACCESS_FRESH_STOP,
               PROBE_ACCESS_SILENT } probe_access_mode;
typedef struct {
    int64_t sampled_at, stop_at, high_since;
    bool busy_seen;
} probe_access_gate;

// Bench control: anchor a 20 ms quiet interval to an observed foreign STOP,
// not to the arbitrary time an HTTP request arrived. No silent-bus fallback.
// This avoids observed inter-transaction gaps, but cannot reserve the bus
// against an uncooperative controller starting at an arbitrary later time.
enum { PROBE_GUARDED_IDLE_US = 20000, PROBE_GUARDED_WINDOW_US = 30000 };
static inline bool probe_guarded_sample(probe_access_gate *g, int64_t now,
        bool start, bool stop, bool busy, bool scl, bool sda,
        probe_sync_state sync)
{
    bool gap = g->sampled_at && now - g->sampled_at > PROBE_MAX_SAMPLE_GAP_US;
    g->sampled_at = now;
    if (start || stop || busy || !scl || !sda) {
        bool ordered_stop = !gap && stop && !start && !busy && scl && sda && g->busy_seen;
        g->stop_at = ordered_stop ? now : 0;
        // A passively observed LOW does not imply that the local master's
        // BUS_BUSY bit is set. Retain an earlier START until a STOP arrives.
        if (stop) g->busy_seen = busy;
        else if (start || busy) g->busy_seen = true;
    }
    // With no latched activity, a task switch does not invalidate an already
    // established anchor. A delayed/coalesced STOP cannot create a new anchor.
    if (!g->stop_at || sync != PROBE_SYNC_IDLE) return false;
    int64_t age = now - g->stop_at;
    if (age > PROBE_GUARDED_WINDOW_US) { g->stop_at = 0; return false; }
    return age >= PROBE_GUARDED_IDLE_US;
}

static inline probe_access_mode probe_access_sample(probe_access_gate *g,
        int64_t now, bool start, bool stop, bool busy, bool scl, bool sda,
        probe_sync_state sync)
{
    bool gap = g->sampled_at && now - g->sampled_at > PROBE_MAX_SAMPLE_GAP_US;
    g->sampled_at = now;
    if (gap) {
        g->stop_at = 0;
        g->busy_seen = busy;
        // Latched activity still invalidates the quiet interval. With no
        // events, idle levels and no BUSY, a task switch alone need not starve
        // the long-idle fallback (important when PS5 is asleep).
        g->high_since = probe_quiet_since(g->high_since, now, start || stop,
                                           busy, scl, sda);
        if (sync != PROBE_SYNC_BUSY && g->high_since &&
            now - g->high_since >= PROBE_SILENT_BUS_US)
            return PROBE_ACCESS_SILENT;
        return PROBE_ACCESS_WAIT;
    }
    if (start || busy || !scl || !sda) g->stop_at = 0;
    if (start || busy) g->busy_seen = true;
    if (start && stop) {
        g->stop_at = 0;
        g->busy_seen = busy;
    } else if (stop) {
        g->stop_at = g->busy_seen && !busy ? now : 0;
        g->busy_seen = busy;
    }
    g->high_since = probe_quiet_since(g->high_since, now, start || stop,
                                       busy, scl, sda);
    int64_t quiet = g->high_since ? now - g->high_since : 0;
    if (sync == PROBE_SYNC_IDLE && g->stop_at &&
        now - g->stop_at <= PROBE_STOP_WINDOW_US && quiet >= PROBE_STOP_GUARD_US)
        return PROBE_ACCESS_FRESH_STOP;
    if (sync != PROBE_SYNC_BUSY && quiet >= PROBE_SILENT_BUS_US)
        return PROBE_ACCESS_SILENT;
    return PROBE_ACCESS_WAIT;
}
