#include "indicator.h"
#include "homekit.h"
#include <src/extras/Pixel.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <esp_wifi.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <atomic>

namespace {
#if CONFIG_IDF_TARGET_ESP32C3
constexpr int PIN=-1; // Board RGB hardware is unknown; do not drive a guessed pin.
#else
constexpr int PIN=48;
#endif
constexpr uint32_t MONITOR=1, BLE=2;
constexpr int64_t PULSE_US=180000, GAP_US=60000;
// Direct 8-bit channel values: idle <1%, activity about 3% of full scale.
constexpr uint8_t IDLE_LEVEL=2, ACTIVITY_LEVEL=8;
TaskHandle_t worker=nullptr;
std::atomic<bool> enabled{false};
std::atomic<uint32_t> monitor_commands{0},ble_presses{0},shown{0};

void render(void *){
    Pixel pixel(PIN,"GRB");
    if(!pixel){
        ESP_LOGE("indicator","RGB unavailable on GPIO%d",PIN);
        // Keep a valid notification target even if RMT allocation failed.
        for(;;)ulTaskNotifyTake(pdTRUE,portMAX_DELAY);
    }
    pixel.set(Pixel::Color().RGB(0,0,0));enabled=true;
    ESP_LOGI("indicator","RGB_READY gpio=%d idle=%u activity=%u pulse_ms=180",PIN,IDLE_LEVEL,ACTIVITY_LEVEL);
    uint32_t pending=0,active=0,last=0xffffffff;
    int64_t until=0,gap_until=0,next_network=0;
    bool connected=false;
    for(;;){
        uint32_t events=0;xTaskNotifyWait(0,UINT32_MAX,&events,pdMS_TO_TICKS(20));pending|=events;
        int64_t now=esp_timer_get_time();
        if(now>=next_network){wifi_ap_record_t ap;connected=esp_wifi_sta_get_ap_info(&ap)==ESP_OK;next_network=now+500000;}
        if(active&&now>=until){active=0;gap_until=now+GAP_US;}
        if(!active&&pending&&now>=gap_until){active=(pending&MONITOR)?MONITOR:BLE;pending&=~active;until=now+PULSE_US;}
        uint8_t r=0,g=0,b=0;
        if(active==MONITOR){r=g=ACTIVITY_LEVEL;}
        else if(active==BLE){g=b=ACTIVITY_LEVEL;}
        else if(now<gap_until){} // A short dark gap separates overlapping activity colors.
        else if(!connected){if(now%2000000<400000)r=IDLE_LEVEL;}
        else if(homekit_is_paired()){g=IDLE_LEVEL;}
        else {r=b=IDLE_LEVEL;}
        uint32_t rgb=(uint32_t(r)<<16)|(uint32_t(g)<<8)|b;
        if(rgb!=last){pixel.set(Pixel::Color().RGB(r,g,b));shown=rgb;last=rgb;}
    }
}
}

void indicator_start(){
    if(PIN<0){ESP_LOGI("indicator","RGB disabled for USB bench profile");return;}
    if(xTaskCreate(render,"status_rgb",4096,nullptr,2,&worker)!=pdPASS){worker=nullptr;ESP_LOGE("indicator","RGB worker unavailable");}
}
// Bus/NimBLE callers only post an event. RMT work never runs in their path.
extern "C" void openddpm_monitor_command_sent(){monitor_commands++;if(worker)xTaskNotify(worker,MONITOR,eSetBits);}
void indicator_ble_sent(){ble_presses++;if(worker)xTaskNotify(worker,BLE,eSetBits);}
cJSON *indicator_status(){
    cJSON *value=cJSON_CreateObject();cJSON_AddBoolToObject(value,"enabled",enabled.load());
    cJSON_AddNumberToObject(value,"gpio",PIN);cJSON_AddNumberToObject(value,"idleLevel",IDLE_LEVEL);
    cJSON_AddNumberToObject(value,"activityLevel",ACTIVITY_LEVEL);cJSON_AddNumberToObject(value,"pulseMs",PULSE_US/1000);
    cJSON_AddNumberToObject(value,"monitorCommands",monitor_commands.load());cJSON_AddNumberToObject(value,"blePresses",ble_presses.load());
    cJSON_AddNumberToObject(value,"rgb",shown.load());return value;
}
