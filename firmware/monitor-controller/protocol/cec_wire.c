#include "cec_wire.h"
#include <string.h>
#ifdef ESP_PLATFORM
#include <esp_attr.h>
#define WIRE_IRAM IRAM_ATTR
#else
#define WIRE_IRAM
#endif

void cec_wire_init(cec_wire *w, uint32_t now) {
    memset(w, 0, sizeof *w);
    w->address = 15; w->previous = true; w->last_tick = w->quiet_since = now;
}
bool cec_wire_send(cec_wire *w, const uint8_t *data, unsigned length) {
    if (!data || !length || length > 16 || w->result == CEC_PENDING) return false;
    memcpy(w->tx, data, length); w->tx_len = length;
    w->tx_phase = 0; w->tx_byte = w->tx_bit = 0; w->result = CEC_PENDING;
    return true;
}
static void WIRE_IRAM finish(cec_wire *w, enum cec_result result, uint32_t now) {
    w->low = w->ack_low = w->receiving = false;
    w->tx_phase = 0; w->result = result; w->quiet_since = now;
}
void WIRE_IRAM cec_wire_cancel(cec_wire *w, uint32_t now) { finish(w, CEC_CANCELLED, now); }
static bool WIRE_IRAM bit_value(const cec_wire *w) {
    if (w->tx_bit < 8) return (w->tx[w->tx_byte] >> (7 - w->tx_bit)) & 1;
    return w->tx_bit == 9 || w->tx_byte + 1 == w->tx_len;
}
static void WIRE_IRAM receive(cec_wire *w, uint32_t now, bool high) {
    if (w->ack_low && now - w->ack_since >= 1500) w->low = w->ack_low = false;
    if (high == w->previous) {
        if (w->receiving && now - w->falling > 5000) w->receiving = false;
        return;
    }
    if (!high) {
        uint32_t period = now - w->falling;
        if (w->receiving) {
            unsigned min = w->start_received ? 4300 : 2050, max = w->start_received ? 4700 : 2750;
            if (period < min || period > max) w->receiving = false;
            w->start_received = false;
        }
        w->falling = now;
        if (w->receiving && w->rx_bit == 9 && w->rx_len &&
            (w->rx[0] & 15) == w->address && w->address != 15 && !w->message_len) {
            w->low = w->ack_low = true; w->ack_since = now;
        }
        return;
    }
    uint32_t duration = now - w->falling;
    if (duration >= 3500 && duration <= 3900) {
        w->receiving = w->start_received = true;
        w->rx_len = w->rx_byte = w->rx_bit = 0;
        return;
    }
    if (!w->receiving) return;
    bool one = duration >= 400 && duration <= 800;
    if (!one && !(duration >= 1300 && duration <= 1750)) { w->receiving = false; return; }
    if (w->rx_bit < 8) {
        w->rx_byte = (w->rx_byte << 1) | one;
        if (++w->rx_bit == 8) {
            if (w->rx_len == 16) { w->receiving = false; return; }
            w->rx[w->rx_len++] = w->rx_byte; w->rx_byte = 0;
        }
    } else if (w->rx_bit == 8) { w->eom = one; w->rx_bit++; }
    else {
        if (w->eom) {
            if (!w->message_len && ((w->rx[0] & 15) == w->address || (w->rx[0] & 15) == 15)) {
                for (unsigned i = 0; i < w->rx_len; i++) w->message[i] = w->rx[i];
                w->message_len = w->rx_len;
            }
            w->receiving = false;
        }
        w->rx_bit = 0;
    }
}
void WIRE_IRAM cec_wire_tick(cec_wire *w, uint32_t now, bool high) {
    if (now - w->last_tick > 200) {
        if (w->tx_phase) finish(w, CEC_TIMING, now);
        w->receiving = w->low = w->ack_low = false;
        w->quiet_since = now;
    }
    w->last_tick = now;
    if (!high) w->quiet_since = now;
    if (!w->tx_phase) {
        receive(w, now, high); w->previous = high;
        // Seven bit periods also covers the shorter retry/new-initiator gaps.
        if (w->result != CEC_PENDING || !high || now - w->quiet_since < 16800) return;
        w->receiving = false; w->low = true; w->tx_phase = 1; w->phase_since = now;
        return;
    }
    w->previous = high;
    uint32_t elapsed = now - w->phase_since;
    if (w->tx_phase == 1) {
        if (elapsed >= 3700) w->low = false;
        if (elapsed >= 4100 && !high) { finish(w, CEC_COLLISION, now); return; }
        if (elapsed < 4500) return;
        w->tx_phase = 2; w->phase_since = now; w->low = true; w->sampled = false;
        return;
    }
    bool one = bit_value(w);
    if (elapsed >= (one ? 600U : 1500U)) w->low = false;
    if (one && !w->sampled && elapsed >= 1000) {
        w->sampled = true;
        if (w->tx_bit == 9) {
            bool broadcast = (w->tx[0] & 15) == 15;
            if (high != broadcast) { finish(w, CEC_NACK, now); return; }
        } else if (!high) { finish(w, CEC_COLLISION, now); return; }
    }
    if (elapsed >= 1900 && !high) { finish(w, CEC_COLLISION, now); return; }
    if (elapsed < 2400) return;
    if (++w->tx_bit == 10) {
        w->tx_bit = 0;
        if (++w->tx_byte == w->tx_len) { finish(w, CEC_ACK, now); return; }
    }
    w->phase_since = now; w->low = true; w->sampled = false;
}
bool cec_hdmi_visible(unsigned layout, unsigned main, unsigned secondary) {
    return main == 17 || (layout != 0 && secondary == 17);
}
