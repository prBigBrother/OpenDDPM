#include "hdmi_settings.h"
#include <atomic>
#include <nvs.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>

namespace {
std::atomic<bool> enabled{false};
SemaphoreHandle_t mutex;
}

void silent_hdmi_start() {
    if (!mutex) mutex = xSemaphoreCreateMutex();
    nvs_handle_t handle;
    uint8_t value = 0;
    if (nvs_open("hdmi_settings", NVS_READONLY, &handle) == ESP_OK) {
        if (nvs_get_u8(handle, "silent", &value) != ESP_OK || value > 1) value = 0;
        nvs_close(handle);
    }
    enabled = value == 1;
}

bool silent_hdmi_enabled() { return enabled.load(); }

const char *silent_hdmi_configure(bool value) {
    if (!mutex) return "hdmi_settings_unavailable";
    xSemaphoreTake(mutex, portMAX_DELAY);
    if (enabled.load() == value) { xSemaphoreGive(mutex); return nullptr; }
    nvs_handle_t handle;
    esp_err_t result = nvs_open("hdmi_settings", NVS_READWRITE, &handle);
    if (result == ESP_OK) {
        result = nvs_set_u8(handle, "silent", value ? 1 : 0);
        if (result == ESP_OK) result = nvs_commit(handle);
        nvs_close(handle);
    }
    if (result == ESP_OK) enabled = value;
    xSemaphoreGive(mutex);
    return result == ESP_OK ? nullptr : "hdmi_settings_save_failed";
}
