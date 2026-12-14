#include "shared_bus.h"
#include "bus_policy.h"
#include "ddc.h"
#include "driver/gpio.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_private/periph_ctrl.h"
#include "esp_private/gpio.h"
#include "esp_rom_gpio.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "esp_idf_version.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "hal/i2c_hal.h"
#include "hal/gpio_ll.h"
#include "soc/i2c_periph.h"
#include "soc/i2c_reg.h"
#include "soc/periph_defs.h"
#include "soc/gpio_struct.h"
#include "soc/gpio_reg.h"
#include <stdatomic.h>

#if !(CONFIG_IDF_TARGET_ESP32S3 || CONFIG_IDF_TARGET_ESP32C3) || ESP_IDF_VERSION != ESP_IDF_VERSION_VAL(5, 5, 1)
#error "This experimental register backend requires ESP32-S3/C3 / ESP-IDF 5.5.1"
#endif

#if CONFIG_IDF_TARGET_ESP32C3
// USB bench profile: avoid C3 boot strapping pins GPIO8/9.
enum { SDA = GPIO_NUM_4, SCL = GPIO_NUM_5, PORT = 0, CLK_HZ = 40000000 };
#else
enum { SDA = GPIO_NUM_8, SCL = GPIO_NUM_9, PORT = 0, CLK_HZ = 40000000 };
#endif
static i2c_hal_context_t hal;
static _Atomic uint32_t attempts, result_counts[8];
static _Atomic uint32_t invalid_vcp_replies;
static _Atomic uint32_t fresh_stop_starts, silent_bus_starts, expired_access_windows, dense_quiet_grants;
static _Atomic uint32_t last_stop_to_start_us;
static _Atomic int last_result = BUS_OK;
static portMUX_TYPE diagnostics_mux = portMUX_INITIALIZER_UNLOCKED;
static probe_bus_failure failure_history[PROBE_FAILURE_HISTORY];
static uint32_t failure_count;
static probe_bus_failure current_transfer; // Single bus owner only.
static bool fault_latched;
static int64_t job_deadline;
static bool diagnostic_guard_next_transfer;
static _Atomic uint32_t guarded_attempts, guarded_stops_seen, guarded_stop_anchors, guarded_grants, guarded_max_age_us;
void probe_bus_set_deadline(int64_t deadline_us){job_deadline=deadline_us;}
static bool expired(void){return job_deadline&&esp_timer_get_time()>=job_deadline;}
static int64_t bounded_deadline(int64_t duration){
    int64_t end=esp_timer_get_time()+duration;return job_deadline&&job_deadline<end?job_deadline:end;
}
static probe_sync_state synchronization;
static const char *TAG = "shared_bus";

// Bench-only output to the independent S3 analyzer, NEVER to the DDC bus.
// Hardware matrix fan-out shows I2C's SCL output, not the sampled bus input.
// During a transfer: LOW = local SCL output low, HIGH = release request.
// Outside transfers force HIGH, including peripheral reset/rearm. At the
// attach/release boundary this is not an exact pad-OE trace (software latency).
#ifdef OPENDDPM_DIAG_SCL_MIRROR_GPIO
#if !CONFIG_IDF_TARGET_ESP32C3 || OPENDDPM_DIAG_SCL_MIRROR_GPIO != 6
#error "Diagnostic mirror is reserved for C3 GPIO6 -> analyzer S3 GPIO10"
#endif
static void scl_mirror_idle(void)
{
    ESP_ERROR_CHECK(gpio_set_level(OPENDDPM_DIAG_SCL_MIRROR_GPIO, 1));
    // This API selects the GPIO latch and enables output; peripheral route off.
    ESP_ERROR_CHECK(gpio_output_enable(OPENDDPM_DIAG_SCL_MIRROR_GPIO));
    gpio_ll_set_output_enable_ctrl(&GPIO, OPENDDPM_DIAG_SCL_MIRROR_GPIO, false, false);
}

static void scl_mirror_init(void)
{
    ESP_ERROR_CHECK(gpio_set_level(OPENDDPM_DIAG_SCL_MIRROR_GPIO, 1));
    const gpio_config_t config = {
        .pin_bit_mask = 1ULL << OPENDDPM_DIAG_SCL_MIRROR_GPIO,
        .mode = GPIO_MODE_INPUT_OUTPUT, // push-pull only on isolated test lead
        .pull_up_en = GPIO_PULLUP_DISABLE, .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&config));
    scl_mirror_idle();
}

static void scl_mirror_attach(void)
{
    esp_rom_gpio_connect_out_signal(OPENDDPM_DIAG_SCL_MIRROR_GPIO,
                                    i2c_periph_signal[PORT].scl_out_sig, false, false);
    // Read the raw output signal even when peripheral OE is released. The
    // dedicated analyzer lead is push-pull; GPIO5 remains open-drain as before.
    gpio_ll_set_output_enable_ctrl(&GPIO, OPENDDPM_DIAG_SCL_MIRROR_GPIO, false, false);
    gpio_ll_output_enable(&GPIO, OPENDDPM_DIAG_SCL_MIRROR_GPIO);
}
#else
static inline void scl_mirror_idle(void) {}
static inline void scl_mirror_init(void) {}
static inline void scl_mirror_attach(void) {}
#endif

static void release_outputs(void)
{
    // gpio_output_disable also selects GPIO-controlled OE, overriding the
    // peripheral OE. No START/STOP/clear-bus command is issued here.
    ESP_ERROR_CHECK(gpio_output_disable(SDA));
    ESP_ERROR_CHECK(gpio_output_disable(SCL));
    scl_mirror_idle();
}

void probe_bus_init(void)
{
    scl_mirror_init();
    const gpio_config_t config = {
        .pin_bit_mask = (1ULL << SDA) | (1ULL << SCL),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&config));
    // The peripheral is exclusively owned by this application. No stock
    // master driver is linked or installed. Outputs stay disconnected here.
    periph_module_enable(PERIPH_I2C0_MODULE);
    periph_module_reset(PERIPH_I2C0_MODULE);
    i2c_hal_init(&hal, PORT);
    i2c_hal_master_init(&hal);
    i2c_ll_enable_arbitration(hal.dev, true); // HAL's default is false.
    i2c_ll_set_source_clk(hal.dev, I2C_CLK_SRC_XTAL);
    i2c_hal_set_bus_timing(&hal, 100000, I2C_CLK_SRC_XTAL, CLK_HZ);
    i2c_ll_master_set_fractional_divider(hal.dev, 0, 0);
    i2c_hal_master_set_scl_timeout_val(&hal, 2000, CLK_HZ);
    i2c_ll_enable_fifo_mode(hal.dev, true);
    i2c_ll_master_set_filter(hal.dev, 7);
    i2c_ll_disable_intr_mask(hal.dev, UINT32_MAX);
    i2c_ll_clear_intr_mask(hal.dev, UINT32_MAX);
    esp_rom_gpio_connect_in_signal(SDA, i2c_periph_signal[PORT].sda_in_sig, false);
    esp_rom_gpio_connect_in_signal(SCL, i2c_periph_signal[PORT].scl_in_sig, false);
    i2c_ll_update(hal.dev);
    synchronization = PROBE_SYNC_UNKNOWN;
    fault_latched = false;
}

static uint32_t observe_activity(void)
{
    uint32_t raw = hal.dev->int_raw.val;
    uint32_t edges = raw & (I2C_DET_START_INT_RAW | I2C_LL_INTR_MST_COMPLETE);
    synchronization = probe_observed_sync(synchronization, raw & I2C_DET_START_INT_RAW,
                                           raw & I2C_LL_INTR_MST_COMPLETE);
    if (edges) i2c_ll_clear_intr_mask(hal.dev, edges);
    return edges;
}

void probe_bus_observe(void) { (void)observe_activity(); }

void probe_bus_status(void)
{
    probe_bus_observe();
    ESP_LOGI(TAG, "STATUS scl=%d sda=%d bus_busy=%d saw_stop=%d fault=%d arbitration_enabled=%d raw=0x%08lx",
        gpio_get_level(SCL), gpio_get_level(SDA), i2c_ll_is_bus_busy(hal.dev),
        synchronization == PROBE_SYNC_IDLE, fault_latched, hal.dev->ctr.arbitration_en,
        (unsigned long)hal.dev->int_raw.val);
}

void probe_bus_rearm(void)
{
    // BUS_BUSY and malformed DDC replies do not fault our peripheral. Resetting
    // here would discard a known foreign START and permit the attachment
    // heuristic to override it. Leave observation running in these cases.
    if (!fault_latched) return;
    // Explicit local-peripheral reset only, with pad outputs disabled first.
    // No clocks/STOP are sent to HDMI, and the next transfer must observe STOP.
    release_outputs();
    probe_bus_init();
    ESP_LOGI(TAG, "REARM local peripheral reset; pads remain inputs; waiting for a fresh STOP");
}

static probe_bus_result wait_idle(int64_t *access_stop_at, bool guarded)
{
    *access_stop_at = 0;
    if (fault_latched) return BUS_FAULT_LATCHED;
    int64_t deadline = bounded_deadline(guarded ? 2500000 : 300000);
    if (guarded) {
        atomic_fetch_add(&guarded_attempts, 1);
        (void)observe_activity();
        probe_access_gate gate = { .sampled_at = esp_timer_get_time(), .busy_seen = i2c_ll_is_bus_busy(hal.dev) };
        while (esp_timer_get_time() < deadline) {
            uint32_t activity = observe_activity();
            int64_t now = esp_timer_get_time();
            int64_t previous_anchor = gate.stop_at;
            if (activity & I2C_LL_INTR_MST_COMPLETE) atomic_fetch_add(&guarded_stops_seen, 1);
            bool granted = probe_guarded_sample(&gate, now, activity & I2C_DET_START_INT_RAW,
                    activity & I2C_LL_INTR_MST_COMPLETE, i2c_ll_is_bus_busy(hal.dev),
                    gpio_get_level(SCL), gpio_get_level(SDA), synchronization);
            if (gate.stop_at && gate.stop_at != previous_anchor) atomic_fetch_add(&guarded_stop_anchors, 1);
            if (gate.stop_at && now - gate.stop_at > atomic_load(&guarded_max_age_us))
                atomic_store(&guarded_max_age_us, now - gate.stop_at);
            if (granted) {
                atomic_fetch_add(&guarded_grants, 1);
                *access_stop_at = gate.stop_at;
                return BUS_OK;
            }
            esp_rom_delay_us(5);
        }
        return BUS_BUSY;
    }
#ifdef OPENDDPM_SHARED_DDC_GUARD
    int64_t quiet_since = 0;
    const int64_t waiting_since = esp_timer_get_time();
    while (esp_timer_get_time() < deadline) {
        uint32_t activity = observe_activity();
        int64_t now = esp_timer_get_time();
        bool scl = gpio_get_level(SCL), sda = gpio_get_level(SDA);
        bool busy = i2c_ll_is_bus_busy(hal.dev);
        quiet_since = probe_quiet_since(quiet_since, now, activity, busy, scl, sda);
        if (probe_shared_can_start(synchronization, busy, scl, sda,
                                  quiet_since ? now - quiet_since : 0)) return BUS_OK;
        if (probe_shared_dense_can_start(synchronization, busy, scl, sda,
                quiet_since ? now - quiet_since : 0, now - waiting_since)) {
            atomic_fetch_add(&dense_quiet_grants, 1);
            return BUS_OK;
        }
        esp_rom_delay_us(5);
    }
    return BUS_BUSY;
#endif
#ifdef OPENDDPM_DIAG_FRESH_STOP_ACCESS
    // Consume previously latched events before starting the fresh observer.
    // These events have no trustworthy timestamp and cannot grant access.
    (void)observe_activity();
    probe_access_gate gate = { .sampled_at = esp_timer_get_time(),
                              .busy_seen = i2c_ll_is_bus_busy(hal.dev) };
#else
    int64_t high_since = 0;
#endif
    while (esp_timer_get_time() < deadline) {
        uint32_t activity = observe_activity();
        int64_t now = esp_timer_get_time();
        bool scl = gpio_get_level(SCL), sda = gpio_get_level(SDA);
        bool busy = i2c_ll_is_bus_busy(hal.dev);
#ifdef OPENDDPM_DIAG_FRESH_STOP_ACCESS
        probe_access_mode mode = probe_access_sample(&gate, now,
            activity & I2C_DET_START_INT_RAW, activity & I2C_LL_INTR_MST_COMPLETE,
            busy, scl, sda, synchronization);
        if (mode != PROBE_ACCESS_WAIT) {
            *access_stop_at = mode == PROBE_ACCESS_FRESH_STOP ? gate.stop_at : 0;
            return BUS_OK;
        }
#else
        high_since = probe_quiet_since(high_since, now, activity, busy, scl, sda);
        if (probe_can_start(fault_latched, probe_idle_established(synchronization, high_since ? now - high_since : 0), busy, scl, sda,
                            high_since ? now - high_since : 0)) return BUS_OK;
#endif
        esp_rom_delay_us(5);
    }
    return BUS_BUSY;
}

static probe_bus_result await_nack_stop(void)
{
    // Hardware ACK checking terminates with STOP on NACK. A second software
    // STOP could interrupt the next controller after the hardware released the
    // bus. Observe completion only; arbitration/error still takes precedence.
    int64_t deadline = bounded_deadline(5000);
    while (esp_timer_get_time() < deadline) {
        uint32_t raw = hal.dev->int_raw.val;
        probe_bus_result result = probe_nack_completion(raw & I2C_LL_INTR_ARBITRATION,
            raw & (I2C_LL_INTR_TIMEOUT | I2C_LL_INTR_ST_TO | I2C_SCL_MAIN_ST_TO_INT_RAW),
            raw & (I2C_RXFIFO_OVF_INT_RAW | I2C_TXFIFO_OVF_INT_RAW | I2C_MST_TXFIFO_UDF_INT_RAW),
            raw & I2C_LL_INTR_MST_COMPLETE);
        if (result != BUS_BUSY) return result;
        esp_rom_delay_us(5);
    }
    return BUS_TIMEOUT;
}

static probe_bus_result transfer_impl(uint8_t address, const uint8_t *tx, size_t tx_len,
                                 uint8_t *rx, size_t rx_len)
{
    if ((address != 0x37 && address != 0x50) || tx_len > 30 || rx_len > 128 ||
        (!tx_len && !rx_len) || (tx_len && !tx) || (rx_len && !rx)) return BUS_ARGUMENT_ERROR;
    if(expired())return BUS_TIMEOUT;
    int64_t access_stop_at = 0;
    bool guarded = diagnostic_guard_next_transfer;
    diagnostic_guard_next_transfer = false;
    __attribute__((unused)) int64_t access_window_us = guarded ? PROBE_GUARDED_WINDOW_US : PROBE_STOP_WINDOW_US;
    probe_bus_result result = wait_idle(&access_stop_at, guarded);
    if (result != BUS_OK) return result;
    uint8_t fifo[32];
    size_t count = 0;
    i2c_ll_hw_cmd_t commands[8] = {0};
    for (size_t i = 0; i < 8; ++i) commands[i].op_code = I2C_LL_CMD_END;
    int n = 0;
    commands[n++] = (i2c_ll_hw_cmd_t){ .op_code = I2C_LL_CMD_RESTART };
    fifo[count++] = (uint8_t)((address << 1) | (tx_len ? 0 : 1));
    if (tx_len) {
        for (size_t i = 0; i < tx_len; ++i) fifo[count++] = tx[i];
        commands[n++] = (i2c_ll_hw_cmd_t){ .op_code = I2C_LL_CMD_WRITE, .byte_num = tx_len + 1, .ack_en = 1 };
        if (rx_len) {
            commands[n++] = (i2c_ll_hw_cmd_t){ .op_code = I2C_LL_CMD_RESTART };
            fifo[count++] = (uint8_t)((address << 1) | 1);
            commands[n++] = (i2c_ll_hw_cmd_t){ .op_code = I2C_LL_CMD_WRITE, .byte_num = 1, .ack_en = 1 };
        }
    } else {
        commands[n++] = (i2c_ll_hw_cmd_t){ .op_code = I2C_LL_CMD_WRITE, .byte_num = 1, .ack_en = 1 };
    }
    if (rx_len > 1) commands[n++] = (i2c_ll_hw_cmd_t){ .op_code = I2C_LL_CMD_READ, .byte_num = rx_len - 1, .ack_val = 0 };
    if (rx_len) commands[n++] = (i2c_ll_hw_cmd_t){ .op_code = I2C_LL_CMD_READ, .byte_num = 1, .ack_val = 1 };
    const int stop_index = n;
    commands[n++] = (i2c_ll_hw_cmd_t){ .op_code = I2C_LL_CMD_STOP };

    i2c_ll_txfifo_rst(hal.dev);
    i2c_ll_rxfifo_rst(hal.dev);
    // Preserve START/STOP observations while preparing the local FIFO.
    i2c_ll_clear_intr_mask(hal.dev, UINT32_MAX & ~(I2C_DET_START_INT_RAW | I2C_LL_INTR_MST_COMPLETE));
    for (int i = 0; i < 8; ++i) i2c_ll_master_write_cmd_reg(hal.dev, commands[i], i);
    i2c_ll_write_txfifo(hal.dev, fifo, count);
    // Final check before connecting the hardware's open-drain outputs.
    if ((hal.dev->int_raw.val & (I2C_DET_START_INT_RAW | I2C_LL_INTR_MST_COMPLETE)) ||
        i2c_ll_is_bus_busy(hal.dev) || !gpio_get_level(SCL) || !gpio_get_level(SDA)) return BUS_BUSY;
    if(expired())return BUS_TIMEOUT;
#ifdef OPENDDPM_DIAG_FRESH_STOP_ACCESS
    if (access_stop_at && esp_timer_get_time() - access_stop_at > access_window_us) {
        atomic_fetch_add_explicit(&expired_access_windows, 1, memory_order_relaxed);
        return BUS_BUSY;
    }
#endif
    ESP_ERROR_CHECK(gpio_od_enable(SDA));
    ESP_ERROR_CHECK(gpio_od_enable(SCL));
    ESP_ERROR_CHECK(gpio_set_level(SDA, 1));
    ESP_ERROR_CHECK(gpio_set_level(SCL, 1));
    esp_rom_gpio_connect_out_signal(SDA, i2c_periph_signal[PORT].sda_out_sig, false, false);
    esp_rom_gpio_connect_out_signal(SCL, i2c_periph_signal[PORT].scl_out_sig, false, false);
    uint32_t pad_enable = REG_READ(GPIO_ENABLE_REG);
    uint32_t sda_route = GPIO.func_out_sel_cfg[SDA].val;
    uint32_t scl_route = GPIO.func_out_sel_cfg[SCL].val;
    scl_mirror_attach();
#if defined(OPENDDPM_DIAG_FRESH_STOP_ACCESS) || defined(OPENDDPM_SHARED_DDC_GUARD)
    // A task switch while attaching pads can also consume the access window.
    // Keep only the final check + hardware START atomic against task switching.
    // External START can still race electrically; hardware arbitration remains.
    portENTER_CRITICAL(&diagnostics_mux);
    int64_t access_age = access_stop_at ? esp_timer_get_time() - access_stop_at : 0;
    bool reject_access = (access_stop_at && access_age > access_window_us) ||
        (hal.dev->int_raw.val & (I2C_DET_START_INT_RAW | I2C_LL_INTR_MST_COMPLETE)) || i2c_ll_is_bus_busy(hal.dev) ||
        !gpio_get_level(SCL) || !gpio_get_level(SDA);
    if (!reject_access) {
        i2c_hal_master_trans_start(&hal);
        current_transfer.started = true;
    }
    portEXIT_CRITICAL(&diagnostics_mux);
    if (reject_access) {
        release_outputs();
        if (access_stop_at && access_age > access_window_us)
            atomic_fetch_add_explicit(&expired_access_windows, 1, memory_order_relaxed);
        return BUS_BUSY;
    }
    atomic_store_explicit(&last_stop_to_start_us, access_age, memory_order_relaxed);
    atomic_fetch_add_explicit(access_stop_at ? &fresh_stop_starts : &silent_bus_starts, 1, memory_order_relaxed);
#else
    i2c_hal_master_trans_start(&hal);
    current_transfer.started = true;
#endif

    size_t received = 0;
    int64_t started = esp_timer_get_time();
    int64_t deadline = bounded_deadline(30000);
    result = BUS_TIMEOUT;
    while (esp_timer_get_time() < deadline) {
        uint32_t raw = hal.dev->int_raw.val;
        probe_bus_result error = probe_event_error(raw & I2C_LL_INTR_ARBITRATION,
            raw & (I2C_LL_INTR_TIMEOUT | I2C_LL_INTR_ST_TO | I2C_SCL_MAIN_ST_TO_INT_RAW),
            raw & (I2C_RXFIFO_OVF_INT_RAW | I2C_TXFIFO_OVF_INT_RAW | I2C_MST_TXFIFO_UDF_INT_RAW),
            raw & I2C_LL_INTR_NACK);
        if (error != BUS_OK) { result = error; break; }
        uint32_t available = 0;
        i2c_ll_get_rxfifo_cnt(hal.dev, &available);
        if (available > rx_len - received) { result = BUS_FIFO_ERROR; break; }
        if (available) {
            i2c_ll_read_rxfifo(hal.dev, rx + received, available);
            received += available;
        }
        // A foreign STOP must not be mistaken for completion of our command.
        if ((raw & I2C_LL_INTR_MST_COMPLETE) && i2c_ll_master_is_cmd_done(hal.dev, stop_index)) {
            if (received == rx_len) {
                // Sample terminal errors again after testing command completion:
                // a late arbitration flag must not be hidden by an earlier STOP.
                uint32_t terminal = hal.dev->int_raw.val;
                result = probe_event_error(terminal & I2C_LL_INTR_ARBITRATION,
                    terminal & (I2C_LL_INTR_TIMEOUT | I2C_LL_INTR_ST_TO | I2C_SCL_MAIN_ST_TO_INT_RAW),
                    terminal & (I2C_RXFIFO_OVF_INT_RAW | I2C_TXFIFO_OVF_INT_RAW | I2C_MST_TXFIFO_UDF_INT_RAW),
                    terminal & I2C_LL_INTR_NACK);
                break;
            }
        }
        esp_rom_delay_us(5);
    }
    if (result == BUS_NACK) result = await_nack_stop();
    uint32_t final_raw = hal.dev->int_raw.val;
    current_transfer.raw = final_raw;
    current_transfer.status = hal.dev->sr.val;
    current_transfer.received = received;
    for (int i = 0; i < 8; ++i)
        if (i2c_ll_master_is_cmd_done(hal.dev, i)) current_transfer.commands_done |= 1u << i;
    release_outputs();
    if (result == BUS_OK) {
        // Our completed STOP is known, unlike two coalesced foreign events.
        // Consume our own START/STOP flags so idle does not depend on another
        // controller generating more traffic (e.g. while PS5 is in Rest Mode).
        i2c_ll_clear_intr_mask(hal.dev, I2C_DET_START_INT_RAW | I2C_LL_INTR_MST_COMPLETE);
        synchronization = PROBE_SYNC_IDLE;
    }
    ESP_LOGI(TAG, "TRANSFER address=0x%02x tx=%u rx=%u/%u elapsed_us=%lld raw_before_release=0x%08lx raw_after_release=0x%08lx result=%s",
        address, (unsigned)tx_len, (unsigned)received, (unsigned)rx_len,
        (long long)(esp_timer_get_time() - started), (unsigned long)final_raw,
        (unsigned long)hal.dev->int_raw.val, probe_bus_result_name(result));
    ESP_LOGI(TAG, "TX_PAD enable=0x%08lx sda_route=0x%08lx scl_route=0x%08lx",
        (unsigned long)pad_enable, (unsigned long)sda_route, (unsigned long)scl_route);
    if (received) ESP_LOG_BUFFER_HEX_LEVEL(TAG, rx, received, ESP_LOG_INFO);
    if (result != BUS_OK) {
        fault_latched = true;
        synchronization = PROBE_SYNC_UNKNOWN;
        ESP_LOGW(TAG, "Transaction failed: %s; outputs disabled; no clear/retry; fault latched",
            probe_bus_result_name(result));
    }
    return result;
}

static probe_bus_result transfer(uint8_t address, const uint8_t *tx, size_t tx_len,
                                 uint8_t *rx, size_t rx_len)
{
    atomic_fetch_add_explicit(&attempts, 1, memory_order_relaxed);
    current_transfer = (probe_bus_failure){ .at_us = esp_timer_get_time(),
        .address = address, .tx_len = tx_len, .rx_len = rx_len };
    probe_bus_result result = transfer_impl(address, tx, tx_len, rx, rx_len);
    if (result != BUS_OK) {
        current_transfer.result = result;
        current_transfer.elapsed_us = esp_timer_get_time() - current_transfer.at_us;
        if (!current_transfer.started && hal.dev) {
            current_transfer.raw = hal.dev->int_raw.val;
            current_transfer.status = hal.dev->sr.val;
        }
        portENTER_CRITICAL(&diagnostics_mux);
        failure_history[failure_count++ % PROBE_FAILURE_HISTORY] = current_transfer;
        portEXIT_CRITICAL(&diagnostics_mux);
    }
    atomic_store_explicit(&last_result, result, memory_order_relaxed);
    if ((unsigned)result < 8) atomic_fetch_add_explicit(&result_counts[result], 1, memory_order_relaxed);
    return result;
}

void probe_bus_get_diagnostics(probe_bus_diagnostics *snapshot)
{
    *snapshot = (probe_bus_diagnostics){
        .initialized = hal.dev != NULL,
        .sda_gpio = SDA, .scl_gpio = SCL,
#ifdef OPENDDPM_DIAG_FRESH_STOP_ACCESS
        .fresh_stop_access = true,
#endif
#ifdef OPENDDPM_SHARED_DDC_GUARD
        .shared_guard = true,
#endif
        .guarded_quiet_us = PROBE_GUARDED_IDLE_US,
        .dense_quiet_grants = atomic_load(&dense_quiet_grants),
        .guarded_attempts = atomic_load(&guarded_attempts),
        .guarded_stops_seen = atomic_load(&guarded_stops_seen),
        .guarded_stop_anchors = atomic_load(&guarded_stop_anchors),
        .guarded_grants = atomic_load(&guarded_grants),
        .guarded_max_age_us = atomic_load(&guarded_max_age_us),
        .fresh_stop_starts = atomic_load_explicit(&fresh_stop_starts, memory_order_relaxed),
        .silent_bus_starts = atomic_load_explicit(&silent_bus_starts, memory_order_relaxed),
        .expired_access_windows = atomic_load_explicit(&expired_access_windows, memory_order_relaxed),
        .last_stop_to_start_us = atomic_load_explicit(&last_stop_to_start_us, memory_order_relaxed),
#ifdef OPENDDPM_DIAG_SCL_MIRROR_GPIO
        .scl_mirror_gpio = OPENDDPM_DIAG_SCL_MIRROR_GPIO,
        .scl_mirror_high = gpio_get_level(OPENDDPM_DIAG_SCL_MIRROR_GPIO),
        .scl_mirror_routed = GPIO.func_out_sel_cfg[OPENDDPM_DIAG_SCL_MIRROR_GPIO].out_sel == i2c_periph_signal[PORT].scl_out_sig,
#else
        .scl_mirror_gpio = -1,
#endif
        .sda_high = gpio_get_level(SDA), .scl_high = gpio_get_level(SCL),
        .busy = hal.dev && i2c_ll_is_bus_busy(hal.dev),
        .attempts = atomic_load_explicit(&attempts, memory_order_relaxed),
        .invalid_vcp_replies = atomic_load_explicit(&invalid_vcp_replies, memory_order_relaxed),
        .last_result = atomic_load_explicit(&last_result, memory_order_relaxed),
    };
    for (unsigned i = 0; i < 8; ++i)
        snapshot->results[i] = atomic_load_explicit(&result_counts[i], memory_order_relaxed);
    portENTER_CRITICAL(&diagnostics_mux);
    snapshot->failure_count = failure_count;
    unsigned count = failure_count < PROBE_FAILURE_HISTORY ? failure_count : PROBE_FAILURE_HISTORY;
    for (unsigned i = 0; i < count; ++i)
        snapshot->failures[i] = failure_history[(failure_count - count + i) % PROBE_FAILURE_HISTORY];
    portEXIT_CRITICAL(&diagnostics_mux);
}

probe_bus_result probe_read_edid(uint8_t edid[128])
{
    // Short windows avoid holding the shared bus for an entire EDID block.
    for (uint8_t offset = 0; offset < 128; offset += 16) {
        probe_bus_result result = transfer(0x50, &offset, 1, edid + offset, 16);
        if (result != BUS_OK) return result;
    }
    return BUS_OK;
}

probe_bus_result probe_read_header(uint8_t header[16])
{
    const uint8_t offset = 0;
    return transfer(0x50, &offset, 1, header, 16);
}

probe_bus_result probe_get_brightness(uint16_t *value)
{
    return probe_get_vcp(0x10, value);
}

// Optional UI observer. Probe/Matter builds have no LED dependency.
extern void openddpm_monitor_command_sent(void) __attribute__((weak));
probe_bus_result probe_set_vcp(uint8_t code, uint16_t value)
{
    uint8_t request[7];
    size_t length = openddpm_ddc_set(code, value, request, sizeof request);
    if (!length) return BUS_ARGUMENT_ERROR;
    probe_bus_result result = transfer(0x37, request, length, NULL, 0);
    if (result == BUS_OK && openddpm_monitor_command_sent) openddpm_monitor_command_sent();
    if (result == BUS_OK) vTaskDelay(pdMS_TO_TICKS(60));
    return result;
}

probe_bus_result probe_get_vcp(uint8_t code, uint16_t *value)
{
    if (!value) return BUS_ARGUMENT_ERROR;
    uint8_t request[5], reply[11];
    size_t length = openddpm_ddc_get(code, request, sizeof request);
    probe_bus_result result = transfer(0x37, request, length, NULL, 0);
    if (result != BUS_OK) return result;
    // Release the bus while the monitor processes GET. PS5 can use it here.
    vTaskDelay(pdMS_TO_TICKS(50));
    result = transfer(0x37, NULL, 0, reply, sizeof reply);
    // DDC/CI monitor processing time also applies after the reply. Compound
    // firmware operations do not get the natural HTTP/process gaps of a Mac.
    vTaskDelay(pdMS_TO_TICKS(50));
    if (result != BUS_OK) return result;
    if (!openddpm_ddc_reply(reply, sizeof reply, code, value)) {
        atomic_fetch_add_explicit(&invalid_vcp_replies, 1, memory_order_relaxed);
        ESP_LOGW(TAG, "Invalid VCP 0x%02x reply; no value accepted or retried", code);
        ESP_LOG_BUFFER_HEX_LEVEL(TAG, reply, sizeof reply, ESP_LOG_WARN);
        return BUS_ARGUMENT_ERROR;
    }
    return BUS_OK;
}

#ifdef OPENDDPM_DIAG_VCP_STAGES
probe_bus_result probe_diagnostic_vcp_stage(bool request, bool invalid_checksum, uint16_t *value)
{
    uint8_t bytes[11];
    if (request) {
        size_t length = openddpm_ddc_get(0x60, bytes, sizeof bytes);
        // Bench control: same GET, only its checksum differs; never a SET.
        if (invalid_checksum) bytes[length - 1] ^= 1;
        return transfer(0x37, bytes, length, NULL, 0);
    }
    if (!value) return BUS_ARGUMENT_ERROR;
    probe_bus_result result = transfer(0x37, NULL, 0, bytes, sizeof bytes);
    if (result != BUS_OK) return result;
    if (!openddpm_ddc_reply(bytes, sizeof bytes, 0x60, value)) {
        atomic_fetch_add_explicit(&invalid_vcp_replies, 1, memory_order_relaxed);
        return BUS_ARGUMENT_ERROR;
    }
    return BUS_OK;
}

probe_bus_result probe_diagnostic_guarded_read(uint16_t *value)
{
    diagnostic_guard_next_transfer = true;
    probe_bus_result result = probe_diagnostic_vcp_stage(true, false, value);
    diagnostic_guard_next_transfer = false;
    if (result != BUS_OK) return result;
    vTaskDelay(pdMS_TO_TICKS(50));
    diagnostic_guard_next_transfer = true;
    result = probe_diagnostic_vcp_stage(false, false, value);
    diagnostic_guard_next_transfer = false;
    return result;
}
#endif

const char *probe_bus_result_name(probe_bus_result result)
{
    static const char *names[] = { "ok", "busy", "arbitration_lost", "nack", "timeout",
        "fifo_error", "fault_latched", "invalid_argument_or_reply" };
    return (unsigned)result < sizeof names / sizeof names[0] ? names[result] : "unknown";
}
