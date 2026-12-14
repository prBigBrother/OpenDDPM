#include "../firmware/monitor-controller/protocol/ddc.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

int main(void) {
    uint8_t packet[7];
    const uint8_t get[] = {0x51, 0x82, 1, 0x10, 0xac};
    assert(openddpm_ddc_get(0x10, packet, sizeof packet) == 5);
    assert(memcmp(packet, get, sizeof get) == 0);
    assert(openddpm_ddc_get(0x10, packet, 4) == 0);
    const uint8_t set[] = {0x51, 0x84, 3, 0xd6, 0, 4, 0x6a};
    assert(openddpm_ddc_set(0xd6, 4, packet, sizeof packet) == 7);
    assert(memcmp(packet, set, sizeof set) == 0);
    assert(openddpm_ddc_set(0xd6, 5, packet, sizeof packet) == 0);
    assert(openddpm_ddc_set(0x10, 101, packet, sizeof packet) == 0);
    assert(openddpm_ddc_set(0xff, 1, packet, sizeof packet) == 0);
    assert(openddpm_ddc_set(0x60, 0x19, packet, 6) == 0);
    assert(openddpm_ddc_write_allowed(0x66, 0x1282));
    assert(!openddpm_ddc_write_allowed(0x66, 0xc2));
    uint8_t reply[] = {0x6e, 0x88, 2, 0, 0xe9, 0, 0, 0xff, 0, 0x24, 0x86, 0};
    uint16_t value = 0;
    assert(openddpm_ddc_reply(reply, sizeof reply, 0xe9, &value) && value == 0x24);
    assert(!openddpm_ddc_reply(reply, 10, 0xe9, &value));
    assert(!openddpm_ddc_reply(reply, sizeof reply, 0xe8, &value));
    for (size_t i = 0; i < 11; ++i) {
        reply[i] ^= 1;
        assert(!openddpm_ddc_reply(reply, sizeof reply, 0xe9, &value));
        reply[i] ^= 1;
    }
    reply[3] = 1;
    assert(!openddpm_ddc_reply(reply, sizeof reply, 0xe9, &value));
    puts("PASS: ESP32 DDC packet vectors, checksum/header/status/code validation, bounds and Dell write limits");
    return 0;
}
