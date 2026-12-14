#pragma once
#include "controller.h"
void presets_init(); // Called by the single controller owner.
cJSON *presets_get();
bool presets_bound_to(const char *serial);
void presets_wake_route(const char *input, char (&address)[18]);
cJSON *presets_put(const MonitorCommand &command);
cJSON *presets_find(const char *id); // Owned copy; caller must cJSON_Delete.
