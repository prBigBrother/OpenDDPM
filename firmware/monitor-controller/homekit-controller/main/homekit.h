#pragma once
#include <cJSON.h>
void homekit_start();
void homekit_tick();
cJSON *homekit_pairing();
cJSON *homekit_model();
unsigned homekit_inputs_count();
bool homekit_is_paired();
