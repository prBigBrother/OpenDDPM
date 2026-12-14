#include <Arduino.h>
#include <HomeSpan.h>
#include "homekit.h"
#include "controller.h"
#include "wake.h"
#include "indicator.h"
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <nvs_flash.h>
#include <cstdlib>
extern "C" void app_main(){
#if CONFIG_IDF_TARGET_ESP32C3
    cJSON_Hooks hooks={malloc,free};
#else
    cJSON_Hooks hooks={[](size_t size)->void*{return heap_caps_malloc(size,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);},free};
#endif
    cJSON_InitHooks(&hooks);
    ESP_ERROR_CHECK(nvs_flash_init());
    initArduino();
    indicator_start();
    controller_start();
    ESP_ERROR_CHECK(wake_configure());
    wake_start();
    homekit_start();
    ESP_LOGI("openddpm","HOMEKIT_CONTROLLER_READY; one owner for HomeKit and HTTP, BLE HID enabled");
    for(;;){homeSpan.poll();homekit_tick();vTaskDelay(pdMS_TO_TICKS(10));}
}

// Arduino's optional autostart task normally supplies this hook. This IDF
// application owns app_main and has no OTA rollback workflow enabled.
extern "C" bool verifyRollbackLater(){return false;}
