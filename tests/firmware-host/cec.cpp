#include <cassert>
#include <cstdio>
#include <vector>
#include "nvs.h"
#include "driver/gpio.h"
#include "driver/gptimer.h"
extern "C" {
#include "cec_wire.h"
}
#define ESP_ERROR_CHECK(x) assert((x)==ESP_OK)
using portMUX_TYPE=int;
#define portMUX_INITIALIZER_UNLOCKED 0
#define portENTER_CRITICAL(x) (void)(x)
#define portEXIT_CRITICAL(x) (void)(x)
#define portENTER_CRITICAL_ISR(x) (void)(x)
#define portEXIT_CRITICAL_ISR(x) (void)(x)
constexpr int NVS_READONLY=1;
static bool nvs_fail=false, stored=false;
static uint8_t nvs_value=0;
esp_err_t nvs_open(const char*,int,nvs_handle_t*h){*h=1;return ESP_OK;}
esp_err_t nvs_get_u8(nvs_handle_t,const char*,uint8_t*v){*v=nvs_value;return stored?ESP_OK:1;}
esp_err_t nvs_set_u8(nvs_handle_t,const char*,uint8_t v){if(nvs_fail)return 1;nvs_value=v;stored=true;return ESP_OK;}
esp_err_t nvs_commit(nvs_handle_t){return ESP_OK;}
void nvs_close(nvs_handle_t){}
static int64_t clock_us=0;
static uint32_t intent=1;
static bool timer_on=false,gpio_low=false,bus_high=true;
static int pin_mode=0;
static gptimer_event_callbacks_t callback;
static cec_wire peers[2];
static unsigned peer_count=0;
static std::vector<std::vector<uint8_t>> received;
static int64_t interrupt_at=0;
static bool disable_interrupt=false;
void vTaskDelay(int64_t);
int64_t esp_timer_get_time(){return clock_us;}
uint32_t controller_input_generation(){return intent;}
esp_err_t gpio_set_level(int,int high){gpio_low=!high;return ESP_OK;}
esp_err_t gpio_set_direction(int,int mode){pin_mode=mode;return ESP_OK;}
esp_err_t gpio_set_pull_mode(int,int){return ESP_OK;}
esp_err_t gpio_config(const gpio_config_t*c){pin_mode=c->mode;return ESP_OK;}
int gpio_get_level(int){return bus_high;}
esp_err_t gptimer_new_timer(const gptimer_config_t*,gptimer_handle_t*h){*h=(void*)1;return ESP_OK;}
esp_err_t gptimer_register_event_callbacks(gptimer_handle_t,const gptimer_event_callbacks_t*c,void*){callback=*c;return ESP_OK;}
esp_err_t gptimer_set_alarm_action(gptimer_handle_t,const gptimer_alarm_config_t*){return ESP_OK;}
esp_err_t gptimer_enable(gptimer_handle_t){return ESP_OK;}
esp_err_t gptimer_disable(gptimer_handle_t){return ESP_OK;}
esp_err_t gptimer_start(gptimer_handle_t){timer_on=true;return ESP_OK;}
esp_err_t gptimer_stop(gptimer_handle_t){timer_on=false;return ESP_OK;}
#include "../../firmware/monitor-controller/controller/main/cec.cpp"
void vTaskDelay(int64_t ms){
 for(int64_t end=clock_us+ms*1000;clock_us<end;){
  clock_us+=50;
  if(interrupt_at&&clock_us>=interrupt_at){interrupt_at=0;if(disable_interrupt)assert(!cec_configure(false));else intent++;}
  bus_high=!(pin_mode&&gpio_low);
  for(unsigned i=0;i<peer_count;i++)bus_high=bus_high&&!peers[i].low;
  if(timer_on)callback.on_alarm(nullptr,nullptr,nullptr);
  for(unsigned i=0;i<peer_count;i++){
   cec_wire_tick(&peers[i],(uint32_t)clock_us,bus_high);
   if(peers[i].message_len){received.emplace_back(peers[i].message,peers[i].message+peers[i].message_len);peers[i].message_len=0;}
  }
 }
}
static void setup(unsigned count=1){
 stop();clock_us=0;intent=1;received.clear();interrupt_at=0;disable_interrupt=false;
 peer_count=count;
 for(unsigned i=0;i<count;i++){cec_wire_init(&peers[i],0);peers[i].address=i?8:4;}
 assert(!cec_configure(true));assert(start());
}
static bool got(uint8_t opcode){for(auto&m:received)if(m.size()>1&&m[1]==opcode)return true;return false;}
int main(){
 cec_start();assert(!enabled&&!wire_enabled&&pin_mode==GPIO_MODE_INPUT&&!gpio_low&&!timer_on);
 assert(!cec_probe());
 assert(cec_set_power(true,1)&&take_pending().epoch==0);
 nvs_fail=true;assert(cec_configure(true)&&!enabled&&!wire_enabled);nvs_fail=false;
 setup();power_source(true,intent,generation);assert(target==4&&got(0x44)&&got(0x45));
 assert(!strcmp(outcome,"wake_acknowledged"));
 for(auto&m:received)if(m.size()>1&&m[1]==0x44)assert(m.size()==3&&m[2]==0x6d&&m[0]==0xe4);
 auto*s=cec_status();assert(cJSON_IsTrue(cJSON_GetObjectItem(s,"enabled")));cJSON_Delete(s);
 setup();power_source(false,intent,generation);assert(target==4&&got(0x36)&&!got(0x44)&&!got(0x45));
 assert(!strcmp(outcome,"standby_acknowledged"));
 for(auto&m:received)if(m.size()>1&&m[1]==0x36)assert(m.size()==2&&m[0]==0xe4);
 setup();assert(cec_set_power(true,1));intent=2;assert(cec_set_power(false,2));
 auto queued=take_pending();assert(queued.epoch==2&&!queued.on);
 power_source(queued.on,queued.epoch,generation);assert(got(0x36)&&!got(0x44));
 setup();assert(cec_set_power(false,1));intent=2;assert(cec_set_power(true,2));
 assert(!cec_set_power(false,1));queued=take_pending();assert(queued.epoch==2&&queued.on);
 power_source(queued.on,queued.epoch,generation);assert(got(0x44)&&!got(0x36));
 setup();assert(cec_set_power(false,1));assert(!cec_configure(false));assert(take_pending().epoch==0);
 setup();interrupt_at=100000;power_source(false,intent,generation);assert(!got(0x36));
 setup();interrupt_at=100000;disable_interrupt=true;power_source(false,intent,generation);assert(!got(0x36)&&!gpio_low);
 setup(2);power_source(false,intent,generation);assert(!strcmp(outcome,"multiple_sources")&&!got(0x36));
 setup(0);power_source(true,intent,generation);assert(!strcmp(outcome,"no_source")&&!got(0x44));
 setup(2);power_source(true,intent,generation);assert(!strcmp(outcome,"multiple_sources")&&!got(0x44));
 setup();peers[0].address=14;power_source(true,intent,generation);assert(!strcmp(outcome,"address_in_use")&&!got(0x44));
 setup();interrupt_at=100000;power_source(true,intent,generation);assert(!got(0x44));
 setup();interrupt_at=100000;disable_interrupt=true;power_source(true,intent,generation);vTaskDelay(2);
 assert(!enabled&&!gpio_low&&!got(0x44)&&nvs_value==0);
 stop();assert(!timer_on&&pin_mode==GPIO_MODE_INPUT);
 setup();nvs_fail=true;assert(cec_configure(false)&&enabled&&wire_enabled);nvs_fail=false;
 setup();assert(cec_probe());auto probe=take_pending();assert(probe.probe_only&&probe.epoch==intent);
 probe_source(probe.epoch,generation);assert(target==4&&!strcmp(outcome,"source_found"));
 for(const auto &frame:received)assert(frame.size()==1); // Polling never sends any opcode.
 assert(!got(0x36)&&!got(0x44)&&!got(0x45));
 setup();assert(cec_set_power(true,intent));assert(!cec_probe());queued=take_pending();assert(queued.on&&!queued.probe_only);
 setup();assert(cec_probe());assert(!cec_probe());assert(cec_set_power(false,intent));
 queued=take_pending();assert(!queued.on&&!queued.probe_only&&queued.epoch==intent);
 setup(0);probe_source(intent,generation);assert(!strcmp(outcome,"no_source"));
 for(const auto &frame:received)assert(frame.size()==1);
 setup(2);probe_source(intent,generation);assert(!strcmp(outcome,"multiple_sources"));
 for(const auto &frame:received)assert(frame.size()==1);
 setup();interrupt_at=100000;probe_source(intent,generation);assert(target==-1&&!got(0x36)&&!got(0x44));
 assert(!cec_configure(false)&&!wire_enabled);stop();
 puts("PASS: actual CEC service configuration, directed power, cancellation, and address-only probe without power opcodes or overwriting queued power");
}
