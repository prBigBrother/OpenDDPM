#include "cec.h"
#include "controller.h"
extern "C" {
#include "cec_wire.h"
}
#include <atomic>
#include <algorithm>
#include <cstring>
#include <driver/gpio.h>
#include <driver/gptimer.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/semphr.h>
#include <nvs.h>

namespace {
constexpr gpio_num_t PIN = GPIO_NUM_10;
constexpr uint8_t ADDRESS = 14; // Free Use: never impersonate the monitor/TV.
std::atomic<bool> enabled{false};
// Protected by wire_mux. The IRAM ISR must not call an outlined C++ atomic
// helper in flash while NVS/bond writes temporarily disable the cache.
bool wire_enabled = false;
std::atomic<uint32_t> generation{0};
struct PowerIntent { uint32_t epoch = 0; bool on = false; bool probe_only = false; };
PowerIntent pending; // Both fields are protected by wire_mux.
std::atomic<int> target{-1};
std::atomic<unsigned> sent{0}, failures{0};
std::atomic<cec_result> last_result{CEC_IDLE};
std::atomic<const char *> outcome{"disabled"};
SemaphoreHandle_t config_mutex;
portMUX_TYPE wire_mux = portMUX_INITIALIZER_UNLOCKED;
cec_wire wire;
gptimer_handle_t timer;
bool running;

bool IRAM_ATTR tick(gptimer_handle_t, const gptimer_alarm_event_data_t *, void *) {
    portENTER_CRITICAL_ISR(&wire_mux);
    if (wire_enabled)
        cec_wire_tick(&wire, (uint32_t)esp_timer_get_time(), gpio_get_level(PIN));
    else cec_wire_cancel(&wire, (uint32_t)esp_timer_get_time());
    gpio_set_level(PIN, wire.low ? 0 : 1); // OD: 1 releases; never drive high.
    portEXIT_CRITICAL_ISR(&wire_mux);
    return false;
}
bool valid(uint32_t epoch, uint32_t revision) {
    return enabled.load() && generation.load() == revision &&
        (!epoch || controller_input_generation() == epoch);
}
void stop() {
    if (running) { gptimer_stop(timer); gptimer_disable(timer); running = false; }
    gpio_set_level(PIN, 1);
    gpio_set_direction(PIN, GPIO_MODE_INPUT);
    gpio_set_pull_mode(PIN, GPIO_FLOATING);
    portENTER_CRITICAL(&wire_mux);
    cec_wire_init(&wire, (uint32_t)esp_timer_get_time());
    portEXIT_CRITICAL(&wire_mux);
    target = -1;
}
bool start() {
    stop();
    // Configure the released latch before enabling the open-drain output.
    gpio_config_t pin{}; pin.pin_bit_mask = 1ULL << PIN;
    pin.mode = GPIO_MODE_INPUT_OUTPUT_OD;
    if (gpio_config(&pin) != ESP_OK || gptimer_enable(timer) != ESP_OK) return false;
    if (gptimer_start(timer) != ESP_OK) { gptimer_disable(timer); return false; }
    running = true; return true;
}
cec_result transmit(const uint8_t *bytes, unsigned length, uint32_t epoch,
                    uint32_t revision, int64_t deadline, unsigned attempts = 3) {
    cec_result result = CEC_CANCELLED;
    for (unsigned attempt = 0; attempt < attempts && valid(epoch, revision) && esp_timer_get_time() < deadline; attempt++) {
        portENTER_CRITICAL(&wire_mux);
        bool accepted = cec_wire_send(&wire, bytes, length);
        portEXIT_CRITICAL(&wire_mux);
        if (!accepted) { last_result = CEC_CANCELLED; return CEC_CANCELLED; }
        int64_t limit = std::min(deadline, esp_timer_get_time() + 600000);
        do {
            vTaskDelay(pdMS_TO_TICKS(2));
            portENTER_CRITICAL(&wire_mux); result = wire.result; portEXIT_CRITICAL(&wire_mux);
        } while (result == CEC_PENDING && valid(epoch, revision) && esp_timer_get_time() < limit);
        if (result == CEC_PENDING || !valid(epoch, revision)) {
            portENTER_CRITICAL(&wire_mux);
            cec_wire_cancel(&wire, (uint32_t)esp_timer_get_time());
            gpio_set_level(PIN, 1);
            portEXIT_CRITICAL(&wire_mux);
            result = CEC_CANCELLED;
        }
        last_result = result;
        if (result == CEC_ACK) { sent++; return result; }
        if (result == CEC_NACK) return result;
    }
    return result;
}
bool claim(uint32_t epoch, uint32_t revision, int64_t deadline) {
    portENTER_CRITICAL(&wire_mux); bool claimed = wire.address == ADDRESS; portEXIT_CRITICAL(&wire_mux);
    if (claimed) return true;
    uint8_t poll = (ADDRESS << 4) | ADDRESS;
    for (unsigned i = 0; i < 2; i++) {
        auto result = transmit(&poll, 1, epoch, revision, deadline);
        if (result != CEC_NACK) { outcome = result == CEC_ACK ? "address_in_use" : "bus_unavailable"; return false; }
    }
    portENTER_CRITICAL(&wire_mux); wire.address = ADDRESS; portEXIT_CRITICAL(&wire_mux);
    return true;
}
bool discover_source(uint32_t epoch, uint32_t revision, int64_t deadline) {
    outcome = "discovering"; target = -1;
    if (!claim(epoch, revision, deadline)) { failures++; return false; }
    // Source addresses only: recorder, tuner, playback. Never wake a TV/audio
    // system or broadcast power. Refuse ambiguous multi-source topologies.
    int found = -1;
    for (uint8_t address : {1, 2, 3, 4, 6, 7, 8, 9, 10, 11}) {
        uint8_t poll = (ADDRESS << 4) | address;
        auto result = transmit(&poll, 1, epoch, revision, deadline);
        if (result == CEC_ACK) {
            if (found >= 0) { outcome = "multiple_sources"; failures++; return false; }
            found = address;
        } else if (result != CEC_NACK) { outcome = valid(epoch, revision) ? "bus_unavailable" : "cancelled"; failures++; return false; }
    }
    if (found < 0) { outcome = "no_source"; failures++; return false; }
    target = found;
    return true;
}
void probe_source(uint32_t epoch, uint32_t revision) {
    if (discover_source(epoch, revision, esp_timer_get_time() + 6000000))
        outcome = "source_found";
}
void power_source(bool on, uint32_t epoch, uint32_t revision) {
    const int64_t deadline = esp_timer_get_time() + 6000000;
    if (!discover_source(epoch, revision, deadline)) return;
    const int found = target.load();
    if (!on) {
        const uint8_t standby[] = {(uint8_t)((ADDRESS << 4) | found), 0x36};
        auto result = transmit(standby, sizeof standby, epoch, revision, deadline);
        outcome = result == CEC_ACK ? "standby_acknowledged" : valid(epoch, revision) ? "standby_not_acknowledged" : "cancelled";
        if (result != CEC_ACK) failures++;
        return;
    }
    const uint8_t press[] = {(uint8_t)((ADDRESS << 4) | found), 0x44, 0x6d}; // Power On Function
    const uint8_t release[] = {press[0], 0x45};
    auto pressed = transmit(press, sizeof press, epoch, revision, deadline);
    // Always release an accepted/partially delivered key, even if a new preset
    // superseded it. Disabling CEC itself stops all transmission immediately.
    auto released = transmit(release, sizeof release, 0, revision, deadline);
    bool ok = pressed == CEC_ACK && released == CEC_ACK;
    outcome = ok ? "wake_acknowledged" : valid(epoch, revision) ? "wake_not_acknowledged" : "cancelled";
    if (!ok) failures++;
}
void receive(uint32_t revision) {
    uint8_t bytes[16]; unsigned length;
    portENTER_CRITICAL(&wire_mux);
    length = wire.message_len;
    memcpy(bytes, wire.message, length); wire.message_len = 0;
    portEXIT_CRITICAL(&wire_mux);
    if (length < 2 || (bytes[0] & 15) != ADDRESS || (bytes[0] >> 4) == ADDRESS) return;
    if (bytes[1] == 0x00) { // Feature Abort is not evidence of successful wake.
        if (length >= 4 && (bytes[0] >> 4) == target.load()) {
            if (bytes[2] == 0x44) outcome = "power_on_unsupported";
            else if (bytes[2] == 0x36) outcome = "standby_unsupported";
        }
        return;
    }
    uint8_t reply[16] = {(uint8_t)((ADDRESS << 4) | (bytes[0] >> 4))}; unsigned size = 0;
    switch (bytes[1]) {
        case 0x9f: reply[1] = 0x9e; reply[2] = 0x05; size = 3; break; // CEC 1.4
        case 0x8f: reply[1] = 0x90; reply[2] = 0x00; size = 3; break; // Controller powered
        case 0x46: memcpy(reply + 1, "\x47OpenDDPM", 9); size = 10; break;
        default: reply[1] = 0x00; reply[2] = bytes[1]; reply[3] = 0x00; size = 4; break;
    }
    // No invented HDMI physical address: this is a sideband controller.
    transmit(reply, size, 0, revision, esp_timer_get_time() + 300000, 1);
}
PowerIntent take_pending() {
    portENTER_CRITICAL(&wire_mux);
    PowerIntent result = pending; pending = {};
    portEXIT_CRITICAL(&wire_mux);
    return result;
}
void worker(void *) {
    uint32_t active_revision = 0;
    for (;;) {
        xSemaphoreTake(config_mutex, portMAX_DELAY);
        uint32_t revision = generation.load();
        bool active = enabled.load();
        PowerIntent intent = take_pending();
        xSemaphoreGive(config_mutex);
        if (!active) {
            if (running) stop();
            outcome = "disabled";
        } else {
            if (!running || revision != active_revision) {
                if (!start()) { stop(); outcome = "driver_error"; vTaskDelay(pdMS_TO_TICKS(200)); continue; }
                active_revision = revision; outcome = "idle";
            }
            if (intent.probe_only && valid(intent.epoch, revision)) probe_source(intent.epoch, revision);
            else if (intent.epoch && valid(intent.epoch, revision)) power_source(intent.on, intent.epoch, revision);
            receive(revision);
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}
}
void cec_start() {
    config_mutex = xSemaphoreCreateMutex(); assert(config_mutex);
    cec_wire_init(&wire, (uint32_t)esp_timer_get_time()); stop();
    gptimer_config_t config{}; config.clk_src = GPTIMER_CLK_SRC_DEFAULT;
    config.direction = GPTIMER_COUNT_UP; config.resolution_hz = 1000000; config.intr_priority = 3;
    ESP_ERROR_CHECK(gptimer_new_timer(&config, &timer));
    gptimer_event_callbacks_t callbacks{}; callbacks.on_alarm = tick;
    ESP_ERROR_CHECK(gptimer_register_event_callbacks(timer, &callbacks, nullptr));
    gptimer_alarm_config_t alarm{}; alarm.alarm_count = 50; alarm.flags.auto_reload_on_alarm = true;
    ESP_ERROR_CHECK(gptimer_set_alarm_action(timer, &alarm));
    nvs_handle_t handle; uint8_t saved = 0;
    if (nvs_open("hdmi_cec", NVS_READONLY, &handle) == ESP_OK) {
        if (nvs_get_u8(handle, "enabled", &saved) != ESP_OK) saved = 0;
        nvs_close(handle);
    }
    enabled = saved == 1;
    portENTER_CRITICAL(&wire_mux); wire_enabled = saved == 1; portEXIT_CRITICAL(&wire_mux);
    generation = 1;
    assert(xTaskCreate(worker, "hdmi_cec", 4096, nullptr, 4, nullptr) == pdPASS);
}
const char *cec_configure(bool value) {
    xSemaphoreTake(config_mutex, portMAX_DELAY);
    if (value == enabled.load()) { xSemaphoreGive(config_mutex); return nullptr; }
    nvs_handle_t handle;
    esp_err_t result = nvs_open("hdmi_cec", NVS_READWRITE, &handle);
    if (result == ESP_OK) {
        result = nvs_set_u8(handle, "enabled", value ? 1 : 0);
        if (result == ESP_OK) result = nvs_commit(handle);
        nvs_close(handle);
    }
    if (result == ESP_OK) {
        portENTER_CRITICAL(&wire_mux); wire_enabled = value; portEXIT_CRITICAL(&wire_mux);
        enabled = value; generation++; take_pending();
    }
    xSemaphoreGive(config_mutex);
    return result == ESP_OK ? nullptr : "storage_failed";
}
bool cec_probe() {
    xSemaphoreTake(config_mutex, portMAX_DELAY);
    portENTER_CRITICAL(&wire_mux);
    bool accepted = enabled.load() && !pending.epoch && !pending.probe_only;
    if (accepted) pending = {controller_input_generation(), false, true};
    portEXIT_CRITICAL(&wire_mux);
    xSemaphoreGive(config_mutex);
    return accepted;
}
bool cec_set_power(bool on, uint32_t epoch) {
    xSemaphoreTake(config_mutex, portMAX_DELAY);
    bool accepted = true;
    if (enabled.load()) {
        accepted = epoch && epoch == controller_input_generation();
        if (accepted) {
            portENTER_CRITICAL(&wire_mux);
            pending = {epoch, on};
            portEXIT_CRITICAL(&wire_mux);
        }
    }
    xSemaphoreGive(config_mutex);
    return accepted;
}
cJSON *cec_status() {
    cJSON *reply = cJSON_CreateObject();
    cJSON_AddBoolToObject(reply, "ok", true); cJSON_AddNumberToObject(reply, "version", 1);
    cJSON_AddBoolToObject(reply, "enabled", enabled.load());
    cJSON_AddNumberToObject(reply, "gpio", PIN);
    cJSON_AddBoolToObject(reply, "busHigh", gpio_get_level(PIN));
    portENTER_CRITICAL(&wire_mux); int address = wire.address; portEXIT_CRITICAL(&wire_mux);
    cJSON_AddNumberToObject(reply, "logicalAddress", address == 15 ? -1 : address);
    cJSON_AddNumberToObject(reply, "targetAddress", target.load());
    cJSON_AddStringToObject(reply, "state", enabled.load() ? outcome.load() : "disabled");
    cJSON_AddNumberToObject(reply, "acknowledgedFrames", sent.load());
    cJSON_AddNumberToObject(reply, "failures", failures.load());
    const char *name="unknown";
    switch(last_result.load()) {
        case CEC_IDLE: name="idle"; break;
        case CEC_PENDING: name="pending"; break;
        case CEC_ACK: name="ack"; break;
        case CEC_NACK: name="nack"; break;
        case CEC_COLLISION: name="collision"; break;
        case CEC_TIMING: name="timing_error"; break;
        case CEC_CANCELLED: name="cancelled"; break;
    }
    cJSON_AddStringToObject(reply, "lastTxResult", name);
    return reply;
}
