#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
typedef struct { uint16_t layout, main, secondary; } monitor_state;
typedef struct { uint8_t code; uint16_t value; } preset_write;
bool preset_state_valid(monitor_state state);
bool preset_state_matches(monitor_state actual, monitor_state target);
/* Independent controller: no requirement to keep the Mac's video input visible. */
size_t preset_plan(monitor_state current, monitor_state target, preset_write output[4]);
