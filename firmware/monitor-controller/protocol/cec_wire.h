#pragma once
#include <stdbool.h>
#include <stdint.h>

/* Open-drain CEC wire engine. Call every 50 us with the observed bus level.
 * No allocation, blocking, GPIO or scheduler dependencies. All access must be
 * serialized by the platform adapter. `low` means pull low; false means release. */
enum cec_result { CEC_IDLE, CEC_PENDING, CEC_ACK, CEC_NACK, CEC_COLLISION, CEC_TIMING, CEC_CANCELLED };
typedef struct {
    bool low, previous, receiving, start_received, eom, ack_low, sampled;
    uint8_t address, tx[16], tx_len, tx_byte, tx_bit, tx_phase;
    uint8_t rx[16], rx_len, rx_byte, rx_bit, message[16], message_len;
    enum cec_result result;
    uint32_t last_tick, quiet_since, phase_since, falling, ack_since;
} cec_wire;
void cec_wire_init(cec_wire *, uint32_t now);
bool cec_wire_send(cec_wire *, const uint8_t *, unsigned length);
void cec_wire_cancel(cec_wire *, uint32_t now);
void cec_wire_tick(cec_wire *, uint32_t now, bool high);

/* A monitor preset includes HDMI only when it is actually visible. */
bool cec_hdmi_visible(unsigned layout, unsigned main, unsigned secondary);
