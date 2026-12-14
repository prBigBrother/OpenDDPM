#pragma once
#include "esp_err.h"
using gptimer_handle_t=void*;
struct gptimer_alarm_event_data_t {};
struct gptimer_config_t {int clk_src=0,direction=0,resolution_hz=0,intr_priority=0;};
struct gptimer_event_callbacks_t {bool(*on_alarm)(gptimer_handle_t,const gptimer_alarm_event_data_t*,void*)=nullptr;};
struct gptimer_alarm_config_t {int alarm_count=0;struct{bool auto_reload_on_alarm=false;}flags;};
constexpr int GPTIMER_CLK_SRC_DEFAULT=0,GPTIMER_COUNT_UP=0;
esp_err_t gptimer_new_timer(const gptimer_config_t*,gptimer_handle_t*);
esp_err_t gptimer_register_event_callbacks(gptimer_handle_t,const gptimer_event_callbacks_t*,void*);
esp_err_t gptimer_set_alarm_action(gptimer_handle_t,const gptimer_alarm_config_t*);
esp_err_t gptimer_enable(gptimer_handle_t);
esp_err_t gptimer_disable(gptimer_handle_t);
esp_err_t gptimer_start(gptimer_handle_t);
esp_err_t gptimer_stop(gptimer_handle_t);
