#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "driver/gpio.h"
#include "driver/usb_serial_jtag.h"
#include "esp_err.h"
#include "esp_log.h"
#include "esp_psram.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "shared_bus.h"

static const char *TAG = "read_probe";

static bool identity(char model[14], char serial[14])
{
    uint8_t edid[128] = {0};
    probe_bus_result result = probe_read_edid(edid);
    if (result != BUS_OK) {
        ESP_LOGW(TAG, "IDENTITY result=%s", probe_bus_result_name(result));
        return false;
    }
    static const uint8_t header[8] = {0,255,255,255,255,255,255,0};
    uint8_t sum = 0;
    for (size_t i = 0; i < sizeof edid; ++i) sum += edid[i];
    ESP_LOGI(TAG, "EDID checksum_sum=0x%02x manufacturer=0x%02x%02x", sum, edid[8], edid[9]);
    ESP_LOG_BUFFER_HEX_LEVEL(TAG, edid, sizeof edid, ESP_LOG_INFO);
    if (memcmp(edid, header, 8) || sum || edid[8] != 0x10 || edid[9] != 0xac) {
        ESP_LOGW(TAG, "IDENTITY rejected: header/checksum/Dell manufacturer mismatch");
        return false;
    }
    model[0] = serial[0] = 0;
    for (int offset = 54; offset <= 108; offset += 18) {
        if (edid[offset] || edid[offset+1] || edid[offset+2]) continue;
        char *dest = edid[offset+3] == 0xfc ? model : edid[offset+3] == 0xff ? serial : NULL;
        if (!dest) continue;
        int used = 0;
        for (int i = 5; i < 18; ++i) {
            uint8_t c = edid[offset+i];
            if (c == 10 || !c) break;
            dest[used++] = (c >= 32 && c <= 126) ? (char)c : '?';
        }
        while (used && dest[used-1] == ' ') --used;
        dest[used] = 0;
    }
    ESP_LOGI(TAG, "IDENTITY vendor=DEL model=%s serial=%s checksum=ok", model, serial);
    if (strcmp(model, "DELL U4025QW")) {
        ESP_LOGW(TAG, "Expected DELL U4025QW; no VCP request will be sent");
        return false;
    }
    return true;
}

static void command(const char *line)
{
    if (!strcmp(line, "status")) { probe_bus_status(); return; }
    if (!strcmp(line, "rearm")) { probe_bus_rearm(); return; }
    if (!strncmp(line, "set ", 4)) {
        char *end;
        long value = strtol(line + 4, &end, 10);
        if (end == line + 4 || *end || value < 0 || value > 100) {
            ESP_LOGW(TAG, "SET rejected: brightness must be 0..100");
            return;
        }
        probe_bus_result result = probe_set_vcp(0x10, (uint16_t)value);
        ESP_LOGI(TAG, "SET_BRIGHTNESS value=%ld result=%s", value, probe_bus_result_name(result));
        return;
    }
    if (!strcmp(line, "header")) {
        uint8_t header[16] = {0};
        probe_bus_result result = probe_read_header(header);
        ESP_LOGI(TAG, "HEADER result=%s", probe_bus_result_name(result));
        return;
    }
    if (!strcmp(line, "brightness")) {
        // Read-only troubleshooting path independent of EDID validity. This
        // does not bind an identity or authorize writes/network control.
        uint16_t value = 0;
        probe_bus_result result = probe_get_brightness(&value);
        if (result == BUS_OK) ESP_LOGI(TAG, "BRIGHTNESS unbound_probe register=0x10 value=%u", (unsigned)value);
        else ESP_LOGW(TAG, "BRIGHTNESS result=%s", probe_bus_result_name(result));
        return;
    }
    if (!strcmp(line, "identity") || !strcmp(line, "read")) {
        char model[14], serial[14];
        if (!identity(model, serial)) return;
        if (!strcmp(line, "read")) {
            uint16_t value = 0;
            probe_bus_result result = probe_get_brightness(&value);
            if (result == BUS_OK) ESP_LOGI(TAG, "BRIGHTNESS register=0x10 value=%u", (unsigned)value);
            else ESP_LOGW(TAG, "BRIGHTNESS result=%s", probe_bus_result_name(result));
        }
        ESP_ERROR_CHECK(gpio_dump_io_configuration(stdout, (1ULL << 8) | (1ULL << 9)));
        return;
    }
    ESP_LOGI(TAG, "Commands: status | header | identity | read | brightness | rearm. No SET, scan, bus-clear or automatic retries.");
}

void app_main(void)
{
    probe_bus_init();
    usb_serial_jtag_driver_config_t usb = { .tx_buffer_size = 2048, .rx_buffer_size = 512 };
    ESP_ERROR_CHECK(usb_serial_jtag_driver_install(&usb));
    ESP_LOGI(TAG, "READ_PROBE_READY; boot=observe only; PSRAM=%zu; no monitor writes", esp_psram_get_size());
    ESP_ERROR_CHECK(gpio_dump_io_configuration(stdout, (1ULL << 8) | (1ULL << 9)));
    char line[32];
    size_t used = 0;
    bool discard = false;
    int64_t last_report = 0;
    while (true) {
        probe_bus_observe();
        char c;
        if (usb_serial_jtag_read_bytes(&c, 1, pdMS_TO_TICKS(20)) == 1) {
            if (c == '\n' || c == '\r') {
                if (!discard && used) { line[used] = 0; command(line); }
                used = 0;
                discard = false;
            } else if (used < sizeof line - 1 && c >= 32 && c <= 126 && !discard) {
                line[used++] = c;
            } else { discard = true; }
        }
        if (esp_timer_get_time() - last_report >= 1000000) {
            probe_bus_status();
            last_report = esp_timer_get_time();
        }
    }
}
