#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    BUS_OK, BUS_BUSY, BUS_ARBITRATION_LOST, BUS_NACK, BUS_TIMEOUT,
    BUS_FIFO_ERROR, BUS_FAULT_LATCHED, BUS_ARGUMENT_ERROR
} probe_bus_result;

enum { PROBE_FAILURE_HISTORY = 8 };
typedef struct {
    int64_t at_us;
    uint32_t elapsed_us, raw, status, commands_done;
    uint16_t tx_len, rx_len, received;
    uint8_t address;
    bool started;
    probe_bus_result result;
} probe_bus_failure;

typedef struct {
    bool initialized, sda_high, scl_high, busy;
    uint8_t sda_gpio, scl_gpio;
    int8_t scl_mirror_gpio; // -1 unless isolated bench diagnostic output enabled.
    bool scl_mirror_high, scl_mirror_routed;
    bool fresh_stop_access, shared_guard;
    uint32_t fresh_stop_starts, silent_bus_starts, expired_access_windows;
    uint32_t guarded_quiet_us, dense_quiet_grants;
    uint32_t guarded_attempts, guarded_stops_seen, guarded_stop_anchors, guarded_grants, guarded_max_age_us;
    uint32_t last_stop_to_start_us; // Zero for silent/legacy access.
    uint32_t attempts, results[8], invalid_vcp_replies;
    probe_bus_result last_result;
    uint32_t failure_count;
    probe_bus_failure failures[PROBE_FAILURE_HISTORY]; // Oldest first; passive snapshot.
} probe_bus_diagnostics;
// Passive snapshot: does not clear flags, reset hardware, or drive either line.
void probe_bus_get_diagnostics(probe_bus_diagnostics *snapshot);

void probe_bus_init(void);
void probe_bus_set_deadline(int64_t deadline_us); // Single owner; zero disables the job budget.
void probe_bus_observe(void);
void probe_bus_status(void);
void probe_bus_rearm(void);
probe_bus_result probe_read_header(uint8_t header[16]);
// Single owner, blocking, no automatic retries. Only EDID base-block read
// and DDC GET requests are available; there is no SET/raw-I2C console API.
probe_bus_result probe_read_edid(uint8_t edid[128]);
probe_bus_result probe_get_brightness(uint16_t *value);
probe_bus_result probe_get_vcp(uint8_t code, uint16_t *value);
#ifdef OPENDDPM_DIAG_VCP_STAGES
// Bench only: one GET request or one response read, never SET or retries.
// A reply-only result is not proof of freshness or association with a request.
probe_bus_result probe_diagnostic_vcp_stage(bool request, bool invalid_checksum, uint16_t *value);
probe_bus_result probe_diagnostic_guarded_read(uint16_t *value);
#endif
probe_bus_result probe_set_vcp(uint8_t code, uint16_t value);
const char *probe_bus_result_name(probe_bus_result result);
