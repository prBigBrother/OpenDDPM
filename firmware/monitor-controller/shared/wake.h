#pragma once
#include <cJSON.h>
#include <esp_err.h>
esp_err_t wake_configure(); // Configure extra services before Matter starts.
void wake_start(); // Called with the CHIP lock after Matter starts.
cJSON *wake_status();
bool wake_pairing();
bool wake_request(unsigned slot, unsigned generation);
bool wake_address(const char *address);
bool wake_targets(const char *const *addresses,unsigned count,bool parallel,uint32_t epoch);
