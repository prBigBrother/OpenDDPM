#include "ddc.h"

static uint8_t checksum(const uint8_t *packet, size_t count, uint8_t seed) {
    for (size_t i = 0; i < count; ++i) seed ^= packet[i];
    return seed;
}

size_t openddpm_ddc_get(uint8_t code, uint8_t *packet, size_t capacity) {
    if (!packet || capacity < 5) return 0;
    packet[0] = 0x51; packet[1] = 0x82; packet[2] = 0x01; packet[3] = code;
    packet[4] = checksum(packet, 4, 0x6e);
    return 5;
}

bool openddpm_ddc_write_allowed(uint8_t code, uint16_t value) {
    switch (code) {
    case 0x60: case 0xe8: return value == 0x0f || value == 0x11 || value == 0x19;
    case 0xe9: return value == 0 || value == 0x24 || value == 0x2a || value == 0x29 || value == 0x21 || value == 0x22;
    case 0xd6: return value == 1 || value == 4; /* Never D6=5: wake is not established. */
    case 0x10: case 0x12: case 0x62: return value <= 100;
    case 0x66: return value < 65535 && (value & 3) >= 1 && (value & 3) <= 2 && ((value >> 6) & 3) < 3;
    case 0xdc: return value == 0 || value == 3 || value == 5;
    case 0x14: return value == 1 || value == 4 || value == 5 || value == 6 || value == 8 || value == 9 || value == 11 || value == 12;
    case 0xf0: return value == 9 || value == 10 || value == 0xa1;
    case 0xea: return value == 0xfe00 || value == 0xfe01;
    default: return false;
    }
}

size_t openddpm_ddc_set(uint8_t code, uint16_t value, uint8_t *packet, size_t capacity) {
    if (!packet || capacity < 7 || !openddpm_ddc_write_allowed(code, value)) return 0;
    packet[0] = 0x51; packet[1] = 0x84; packet[2] = 0x03; packet[3] = code;
    packet[4] = (uint8_t)(value >> 8); packet[5] = (uint8_t)value;
    packet[6] = checksum(packet, 6, 0x6e);
    return 7;
}

bool openddpm_ddc_reply(const uint8_t *packet, size_t size, uint8_t code, uint16_t *value) {
    if (!packet || !value || size < 11 || packet[0] != 0x6e || packet[1] != 0x88 ||
        packet[2] != 2 || packet[3] != 0 || packet[4] != code || checksum(packet, 11, 0x50) != 0) return false;
    *value = ((uint16_t)packet[8] << 8) | packet[9];
    return true;
}
