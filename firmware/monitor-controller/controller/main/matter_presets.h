#pragma once
#include <esp_matter.h>
void matter_presets_init(esp_matter::node_t *node, esp_matter::endpoint_t *parent);
esp_err_t matter_presets_attribute(esp_matter::attribute::callback_type_t type,uint16_t endpoint,uint32_t cluster,uint32_t attribute,esp_matter_attr_val_t *value);
unsigned matter_presets_count();
