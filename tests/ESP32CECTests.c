#include "../firmware/monitor-controller/protocol/cec_wire.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static uint32_t now;
static void bus(cec_wire *a, cec_wire *b, unsigned us) {
    for (unsigned i = 0; i < us; i += 50) {
        now += 50;
        bool high = !a->low && (!b || !b->low);
        cec_wire_tick(a, now, high);
        if (b) cec_wire_tick(b, now, high);
    }
}
static void pair(cec_wire *a, cec_wire *b) {
    now = 0; cec_wire_init(a, now); cec_wire_init(b, now);
    a->address = 14; b->address = 4;
}
int main(void) {
    cec_wire a, b; pair(&a, &b);
    const uint8_t on[] = {0xe4, 0x44, 0x6d}, release[] = {0xe4, 0x45};
    assert(cec_wire_send(&a, on, sizeof on));
    assert(!cec_wire_send(&a, on, sizeof on));
    bus(&a, &b, 120000);
    assert(a.result == CEC_ACK && !a.low && !b.low);
    assert(b.message_len == 3 && !memcmp(b.message, on, 3));
    b.message_len = 0;
    assert(cec_wire_send(&a, release, sizeof release)); bus(&a, &b, 100000);
    assert(a.result == CEC_ACK && b.message_len == 2 && b.message[1] == 0x45);
    b.message_len = 0;
    const uint8_t reply[] = {0x4e, 0x00, 0x44, 0x00};
    assert(cec_wire_send(&b, reply, sizeof reply)); bus(&a, &b, 150000);
    assert(b.result == CEC_ACK && a.message_len == 4 && !memcmp(a.message, reply, 4));

    pair(&a, &b); uint8_t poll = 0xe8;
    assert(cec_wire_send(&a, &poll, 1)); bus(&a, &b, 60000);
    assert(a.result == CEC_NACK && b.message_len == 0);
    pair(&a, &b); poll = 0xe4;
    assert(cec_wire_send(&a, &poll, 1)); bus(&a, &b, 60000);
    assert(a.result == CEC_ACK && b.message_len == 1);

    pair(&a, &b);
    const uint8_t broadcast[] = {0xef, 0x85};
    assert(cec_wire_send(&a, broadcast, 2)); bus(&a, &b, 100000);
    assert(a.result == CEC_ACK && b.message_len == 2 && !b.low);
    pair(&a, &b); assert(cec_wire_send(&a, on, 3));
    bus(&a, NULL, 120000); assert(a.result == CEC_NACK);

    // A lower competing initiator wins arbitration; losing output releases.
    pair(&a, &b); const uint8_t other[] = {0x04, 0x44, 0x6d};
    assert(cec_wire_send(&a, on, 3)); assert(cec_wire_send(&b, other, 3));
    bus(&a, &b, 120000); assert(a.result == CEC_COLLISION && !a.low);

    // Busy/stuck bus never starts a frame, cancellation always releases.
    pair(&a, &b); assert(cec_wire_send(&a, on, 3));
    for (unsigned i = 0; i < 2000; i++) cec_wire_tick(&a, now += 50, false);
    assert(a.result == CEC_PENDING && !a.low);
    cec_wire_cancel(&a, now); assert(!a.low && a.result == CEC_CANCELLED);
    pair(&a, &b); assert(cec_wire_send(&a, on, 3)); bus(&a, NULL, 18000);
    assert(a.low); cec_wire_tick(&a, now += 500, false);
    assert(!a.low && a.result == CEC_TIMING);

    // Full legal frame bounds, overflow rejection, and timestamp wraparound.
    pair(&a, &b); uint8_t full[17] = {0xe4};
    for (unsigned i = 1; i < 17; i++) full[i] = i * 13;
    assert(!cec_wire_send(&a, full, 17) && !cec_wire_send(&a, full, 0));
    assert(cec_wire_send(&a, full, 16)); bus(&a, &b, 450000);
    assert(a.result == CEC_ACK && b.message_len == 16 && !memcmp(b.message, full, 16));
    now = UINT32_MAX - 20000; cec_wire_init(&a, now); cec_wire_init(&b, now); b.address = 4;
    assert(cec_wire_send(&a, on, 3)); bus(&a, &b, 120000); assert(a.result == CEC_ACK);

    assert(!cec_hdmi_visible(0, 15, 17));
    assert(cec_hdmi_visible(0, 17, 15) && cec_hdmi_visible(42, 15, 17));
    assert(!cec_hdmi_visible(42, 15, 25));
    puts("PASS: CEC wire ACK/NACK, directed/broadcast RX, key release, arbitration, busy bus, cancellation, timing faults, bounds, clock wrap and HDMI visibility");
}
