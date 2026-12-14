#ifndef OPENDDPM_DDC_H
#define OPENDDPM_DDC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Pure packet codec: no GPIO, bus recovery, retries or ESP-IDF dependency.
 * The bus backend must supply multi-controller arbitration independently. */
#define OPENDDPM_DDC_ADDRESS 0x37
size_t openddpm_ddc_get(uint8_t code, uint8_t *packet, size_t capacity);
bool openddpm_ddc_write_allowed(uint8_t code, uint16_t value);
size_t openddpm_ddc_set(uint8_t code, uint16_t value, uint8_t *packet, size_t capacity);
bool openddpm_ddc_reply(const uint8_t *packet, size_t size, uint8_t code, uint16_t *value);

#endif
