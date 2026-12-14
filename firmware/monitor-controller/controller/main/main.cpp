#include "controller.h"
#include "matter_presets.h"
#include "wake.h"
#include "controller_private.h"
#include <esp_matter.h>
#include <esp_log.h>
#include <esp_wifi.h>
#include <esp_event.h>
#include <esp_netif.h>
#include <esp_random.h>
#include <mdns.h>
#include <nvs_flash.h>
#include <cstring>
#include <cstdio>
#include <esp_heap_caps.h>
#include <driver/gpio.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <cstdlib>
#include <atomic>
#include <platform/CHIPDeviceLayer.h>
#include <setup_payload/OnboardingCodesUtil.h>

void configure_commissioning();
namespace {
uint16_t monitor_endpoint;
char monitor_serial[64] = {};
std::atomic<bool> ready{false};
bool publishing;
char qr_code[128] = {};
char manual_code[32] = {};

MonitorCommand make_command(MonitorCommand::Operation operation, uint8_t code = 0, uint16_t value = 0)
{
    MonitorCommand command{};
    command.operation = operation; command.code = code; command.value = value;
    snprintf(command.request_id, sizeof command.request_id, "matter-%08lx-%08lx", (unsigned long)esp_random(), (unsigned long)esp_random());
    snprintf(command.serial, sizeof command.serial, "%s", monitor_serial);
    return command;
}
bool success(cJSON *reply) { return cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(reply, "ok")); }
bool discover()
{
    cJSON *reply = controller_request(make_command(MonitorCommand::List));
    const cJSON *row = cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(reply, "monitors"), 0);
    const char *serial = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(row, "serial"));
    bool found = success(reply) && serial && strlen(serial) < sizeof monitor_serial;
    if (found) snprintf(monitor_serial, sizeof monitor_serial, "%s", serial);
    cJSON_Delete(reply); return found;
}
bool read_value(uint8_t code, uint16_t &value)
{
    cJSON *reply = controller_request(make_command(MonitorCommand::Read, code));
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(reply, "value");
    bool ok = success(reply) && cJSON_IsNumber(item);
    if (ok) value = item->valueint;
    cJSON_Delete(reply); return ok;
}
void publish_work(intptr_t packed)
{
    uint8_t code = (packed >> 16) & 255;
    uint16_t value = packed & 65535;
    esp_matter_attr_val_t attribute;
    uint32_t cluster;
    if (code == 0x10 && value <= 100) {
        cluster = 8; attribute = esp_matter_nullable_uint8((value * 254 + 50) / 100);
    } else if (code == 0xd6 && value >= 1 && value <= 4) {
        cluster = 6; attribute = esp_matter_bool(value == 1);
    } else return;
    publishing = true;
    esp_matter::attribute::update(monitor_endpoint, cluster, 0, &attribute);
    publishing = false;
}
void observed_value(uint8_t code, uint16_t value)
{
    chip::DeviceLayer::PlatformMgr().ScheduleWork(publish_work, ((intptr_t)code << 16) | value);
}
esp_err_t attribute_cb(esp_matter::attribute::callback_type_t type, uint16_t endpoint,
                       uint32_t cluster, uint32_t attribute, esp_matter_attr_val_t *value, void *)
{
    esp_err_t preset_result=matter_presets_attribute(type,endpoint,cluster,attribute,value);
    if(preset_result!=ESP_OK)return preset_result;
    if (!ready || publishing || type != esp_matter::attribute::PRE_UPDATE || endpoint != monitor_endpoint ||
        attribute != 0 || (cluster != 6 && cluster != 8)) return ESP_OK;
    if (!monitor_serial[0] && !discover()) return ESP_ERR_INVALID_STATE;
    uint8_t code = cluster == 6 ? 0xd6 : 0x10;
    uint16_t requested = cluster == 6 ? (value->val.b ? 1 : 4) : (value->val.u8 * 100 + 127) / 254;
    cJSON *reply = controller_request(make_command(MonitorCommand::Write, code, requested), 2500);
    bool written = success(reply); cJSON_Delete(reply);
    if (!written) return ESP_FAIL;
    uint16_t actual;
    return read_value(code, actual) && actual == requested ? ESP_OK : ESP_FAIL;
}
esp_err_t identify_cb(esp_matter::identification::callback_type_t, uint16_t, uint8_t, uint8_t, void *) { return ESP_OK; }
void pairing_button(void *) {
    for(;;){
        if(!gpio_get_level(GPIO_NUM_0)){
            unsigned held=0;
            while(!gpio_get_level(GPIO_NUM_0)){
                vTaskDelay(pdMS_TO_TICKS(20));held+=20;
                if(held==3000) {matter_open_pairing();ESP_LOGI("openddpm","BOOT: requested 15 minute Matter commissioning window");}
            }
        }
        vTaskDelay(pdMS_TO_TICKS(20));
    }
}
void ip_event(void *, esp_event_base_t, int32_t, void *data)
{
    const auto *event = static_cast<ip_event_got_ip_t *>(data);
    ESP_LOGI("openddpm", "NETWORK_READY ip=" IPSTR " host=openddpm-esp32.local", IP2STR(&event->ip_info.ip));
    // Matter publishes its own MAC-based hostname. Delegate a separate HTTP
    // hostname so either service can refresh without renaming the other.
    if (mdns_init() == ESP_OK) {
        mdns_ip_addr_t address = {};
        address.addr.type = ESP_IPADDR_TYPE_V4;
        address.addr.u_addr.ip4 = event->ip_info.ip;
        if (mdns_hostname_exists("openddpm-esp32"))
            mdns_delegate_hostname_set_address("openddpm-esp32", &address);
        else mdns_delegate_hostname_add("openddpm-esp32", &address);
        mdns_service_add("OpenDDPM Monitor", "_http", "_tcp", 80, nullptr, 0);
    }
    web_start();
}
}
extern "C" void app_main()
{
    cJSON_Hooks json_hooks={[](size_t size)->void* { return heap_caps_malloc(size,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT); },free};
    cJSON_InitHooks(&json_hooks);
    ESP_ERROR_CHECK(nvs_flash_init());
    controller_start();
    bool found = discover();
    uint16_t value;
    bool on = true;
    uint8_t level = 254;
    if (found && read_value(0x10, value) && value <= 100) level = (value * 254 + 50) / 100;
    if (found && read_value(0xd6, value)) on = value == 1;
    ESP_LOGI("openddpm", "MONITOR_BOOT detected=%d serial=%s", found, monitor_serial);
    esp_matter::node::config_t config;
    snprintf(config.root_node.basic_information.node_label,sizeof config.root_node.basic_information.node_label,"OpenDDPM Dell U4025QW");
    auto *node = esp_matter::node::create(&config, attribute_cb, identify_cb);
    assert(node);
    esp_matter::endpoint::dimmable_light::config_t light;
    light.on_off.on_off = on;
    light.level_control.current_level = level;
    auto *endpoint = esp_matter::endpoint::dimmable_light::create(node, &light, esp_matter::ENDPOINT_FLAG_NONE, nullptr);
    assert(endpoint);
    monitor_endpoint = esp_matter::endpoint::get_id(endpoint);
    esp_matter::endpoint::aggregator::config_t aggregator_config;
    auto *aggregator=esp_matter::endpoint::aggregator::create(node,&aggregator_config,esp_matter::ENDPOINT_FLAG_NONE,nullptr);
    assert(aggregator);
    ESP_ERROR_CHECK(wake_configure());
    configure_commissioning();
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, ip_event, nullptr));
    ESP_ERROR_CHECK(esp_matter::start(nullptr));
    {
        chip::DeviceLayer::StackLock lock;
        chip::MutableCharSpan qr_span(qr_code, sizeof qr_code);
        chip::MutableCharSpan manual_span(manual_code, sizeof manual_code);
        auto rendezvous = chip::RendezvousInformationFlags(chip::RendezvousInformationFlag::kBLE);
        GetQRCode(qr_span, rendezvous);
        GetManualPairingCode(manual_span, rendezvous);
    }
    { chip::DeviceLayer::StackLock lock; matter_presets_init(node,aggregator); wake_start(); }
    controller_set_publish_callback(observed_value);
    ready = true;
    gpio_config_t button={};button.pin_bit_mask=1ULL<<GPIO_NUM_0;button.mode=GPIO_MODE_INPUT;button.pull_up_en=GPIO_PULLUP_ENABLE;
    ESP_ERROR_CHECK(gpio_config(&button));
    assert(xTaskCreate(pairing_button,"matter_button",2048,nullptr,3,nullptr)==pdPASS);
    wifi_config_t wifi = {};
    ESP_ERROR_CHECK(esp_wifi_get_config(WIFI_IF_STA, &wifi));
    if (!wifi.sta.ssid[0]) {
        snprintf(reinterpret_cast<char *>(wifi.sta.ssid), sizeof wifi.sta.ssid, "%s", WIFI_SSID);
        snprintf(reinterpret_cast<char *>(wifi.sta.password), sizeof wifi.sta.password, "%s", WIFI_PASSWORD);
        ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi));
    }
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    {
        chip::DeviceLayer::StackLock lock;
        chip::DeviceLayer::ConnectivityMgr().SetWiFiStationMode(chip::DeviceLayer::ConnectivityManager::kWiFiStationMode_Enabled);
        PrintOnboardingCodes(chip::RendezvousInformationFlags(chip::RendezvousInformationFlag::kBLE));
    }
    ESP_LOGI("openddpm", "CONTROLLER_READY endpoint=%u; one queue for HTTP and Matter", monitor_endpoint);
}

const char *matter_qr_code() { return ready.load() ? qr_code : ""; }
const char *matter_manual_code() { return ready.load() ? manual_code : ""; }
