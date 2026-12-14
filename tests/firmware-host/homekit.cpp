#include <cassert>
#include <cstring>
#include <cstdio>
#include "controller.h"
int64_t clock_us=0;uint32_t epoch=1;bool pending=true,fail_model=true;unsigned blocking_calls=0,begins=0,last_timeout=0;
int64_t esp_timer_get_time(){return clock_us;}
void vTaskDelay(int64_t ms){clock_us+=ms*1000;}
uint32_t controller_input_generation(){return epoch;}
bool controller_transitioning(){return false;}
bool quiet=false,paused=false;
bool controller_hdmi_quiet(){return quiet;}
bool controller_ddc_paused(){return paused;}
void web_start(){}
cJSON *controller_begin(const MonitorCommand&,uint32_t timeout){last_timeout=timeout;begins++;epoch++;return cJSON_Parse(R"({"ok":true,"queued":true})");}
cJSON *controller_poll(const char*){return cJSON_Parse(pending?R"({"ok":true,"queued":true})":R"({"ok":true,"verified":true})");}
cJSON *controller_request(MonitorCommand c,uint32_t){blocking_calls++;assert(c.operation==MonitorCommand::GetPresets);return fail_model?nullptr:cJSON_Parse(R"({"ok":true,"serial":"TEST","revision":3,"presets":[{"id":"00000000-0000-0000-0000-000000000001","name":"Desk","layout":0,"main":15,"secondary":25,"endpoint":3}]})");}
#include "../../firmware/monitor-controller/homekit-controller/main/homekit.cpp"
int main(){
 presets=cJSON_Parse(R"([{"id":"00000000-0000-0000-0000-000000000001","name":"Desk","layout":0,"main":15,"secondary":25,"endpoint":3}])");
 model_json=cJSON_CreateObject();cJSON_AddItemToObject(model_json,"inputs",presets);
 assert(run(3)&&begins==1&&blocking_calls==0&&!fresh());
 assert(last_timeout==15000);
 finish_pending();assert(!pending_request.empty());pending=false;finish_pending();assert(pending_request.empty()&&selected==3&&!observed.valid);
 observed.valid=true;observed.at=clock_us;observed.epoch=epoch-1;assert(!fresh());observed.epoch=epoch;assert(fresh());
 clock_us+=20000000;assert(!fresh());observed.cached=true;quiet=true;assert(fresh());
 paused=true;assert(!fresh());paused=false;epoch++;assert(!fresh());epoch--;
 quiet=false;assert(!fresh());observed.cached=false;observed.at=clock_us;
 model_dirty=true;homekit_tick();assert(model_dirty&&blocking_calls==1);homekit_tick();assert(blocking_calls==1);
 fail_model=false;clock_us+=1000000;homekit_tick();assert(!model_dirty&&built&&blocking_calls==2&&input_count==1);
 assert(power(false)&&last_timeout==40000&&blocking_calls==2);
 puts("PASS: actual HomeKit actions enqueue without blocking, wait for receipts/fresh epochs, and retry a failed model rebuild");
}
