#pragma once
#include "esp_err.h"
using gpio_num_t = int;
constexpr int GPIO_NUM_10=10,GPIO_MODE_INPUT=0,GPIO_MODE_INPUT_OUTPUT_OD=1,GPIO_FLOATING=0;
struct gpio_config_t {unsigned long long pin_bit_mask=0;int mode=0;};
esp_err_t gpio_set_level(int,int);
esp_err_t gpio_set_direction(int,int);
esp_err_t gpio_set_pull_mode(int,int);
esp_err_t gpio_config(const gpio_config_t*);
int gpio_get_level(int);
#define IRAM_ATTR
