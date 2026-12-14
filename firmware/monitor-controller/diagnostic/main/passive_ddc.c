#include <inttypes.h>
#include <stdio.h>

#include "driver/gpio.h"
#include "driver/pulse_cnt.h"
#include "esp_err.h"
#include "esp_flash.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_psram.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

// Observation only: no I2C master, output mode, bus recovery, radio or LED.
enum { SDA_GPIO = GPIO_NUM_8, SCL_GPIO = GPIO_NUM_9, COUNTER_LIMIT = 32767 };
static const char *TAG = "passive_ddc";

static pcnt_unit_handle_t observe_edges(gpio_num_t pin)
{
    pcnt_unit_config_t config = {
        .low_limit = -COUNTER_LIMIT,
        .high_limit = COUNTER_LIMIT,
        .flags.accum_count = 1,
    };
    pcnt_unit_handle_t unit = NULL;
    ESP_ERROR_CHECK(pcnt_new_unit(&config, &unit));
    pcnt_chan_config_t channel_config = {
        .edge_gpio_num = pin,
        .level_gpio_num = -1,
    };
    pcnt_channel_handle_t channel = NULL;
    ESP_ERROR_CHECK(pcnt_new_channel(unit, &channel_config, &channel));
    // IDF 5.5.1's PCNT channel creation briefly enables an internal pull-up.
    // Disable it immediately; the module already provides the external pull-up.
    ESP_ERROR_CHECK(gpio_set_pull_mode(pin, GPIO_FLOATING));
    ESP_ERROR_CHECK(pcnt_channel_set_edge_action(channel,
        PCNT_CHANNEL_EDGE_ACTION_INCREASE, PCNT_CHANNEL_EDGE_ACTION_INCREASE));
    ESP_ERROR_CHECK(pcnt_channel_set_level_action(channel,
        PCNT_CHANNEL_LEVEL_ACTION_KEEP, PCNT_CHANNEL_LEVEL_ACTION_KEEP));
    ESP_ERROR_CHECK(pcnt_unit_add_watch_point(unit, COUNTER_LIMIT));
    ESP_ERROR_CHECK(pcnt_unit_add_watch_point(unit, -COUNTER_LIMIT));
    ESP_ERROR_CHECK(pcnt_unit_enable(unit));
    ESP_ERROR_CHECK(pcnt_unit_clear_count(unit));
    ESP_ERROR_CHECK(pcnt_unit_start(unit));
    return unit;
}

static int finish_edge_window(pcnt_unit_handle_t unit)
{
    // Only the internal counter stops. The GPIO remains an input throughout.
    // These short read/reset gaps make the reported edge counts approximate.
    int count = 0;
    ESP_ERROR_CHECK(pcnt_unit_stop(unit));
    ESP_ERROR_CHECK(pcnt_unit_get_count(unit, &count));
    ESP_ERROR_CHECK(pcnt_unit_clear_count(unit));
    ESP_ERROR_CHECK(pcnt_unit_start(unit));
    return count;
}

void app_main(void)
{
    const uint64_t pins = (1ULL << SDA_GPIO) | (1ULL << SCL_GPIO);
    const gpio_config_t config = {
        .pin_bit_mask = pins,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&config));
    pcnt_unit_handle_t scl_counter = observe_edges(SCL_GPIO);
    pcnt_unit_handle_t sda_counter = observe_edges(SDA_GPIO);

    uint32_t flash_bytes = 0;
    ESP_ERROR_CHECK(esp_flash_get_size(NULL, &flash_bytes));
    ESP_LOGI(TAG, "PASSIVE_ONLY build=%s %s idf=%s reset_reason=%d",
        __DATE__, __TIME__, esp_get_idf_version(), (int)esp_reset_reason());
    ESP_LOGI(TAG, "flash_bytes=%" PRIu32 " psram_bytes=%zu internal_free_bytes=%zu",
        flash_bytes, esp_psram_get_size(),
        heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    ESP_LOGI(TAG, "SDA=GPIO%d SCL=GPIO%d; inputs only; no DDC commands", SDA_GPIO, SCL_GPIO);
    ESP_ERROR_CHECK(gpio_dump_io_configuration(stdout, pins));

    uint32_t samples = 0, scl_low = 0, sda_low = 0;
    int64_t window_start = esp_timer_get_time();
    while (true) {
        int scl = gpio_get_level(SCL_GPIO);
        int sda = gpio_get_level(SDA_GPIO);
        ++samples;
        scl_low += (scl == 0);
        sda_low += (sda == 0);
        int64_t now = esp_timer_get_time();
        if (now - window_start >= 1000000) {
            int scl_edges = finish_edge_window(scl_counter);
            int sda_edges = finish_edge_window(sda_counter);
            ESP_LOGI(TAG, "window_ms=%" PRId64 " SCL=%d SDA=%d edges_scl=%d edges_sda=%d "
                "low_samples_scl=%" PRIu32 "/%" PRIu32 " low_samples_sda=%" PRIu32 "/%" PRIu32,
                (now - window_start) / 1000, scl, sda, scl_edges, sda_edges,
                scl_low, samples, sda_low, samples);
            samples = scl_low = sda_low = 0;
            window_start = now;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}
