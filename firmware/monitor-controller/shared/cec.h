#pragma once
#include <cstdint>
#include <cJSON.h>
void cec_start();
cJSON *cec_status();
// Returns an error string on failure. Configuration belongs to the controller.
const char *cec_configure(bool enabled);
// Queue address polling only; never sends power opcodes or overwrites pending power.
bool cec_probe();
// Latest verified monitor intent wins; false sends directed Standby.
bool cec_set_power(bool on, uint32_t input_epoch);
