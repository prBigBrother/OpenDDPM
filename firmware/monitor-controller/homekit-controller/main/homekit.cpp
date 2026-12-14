#include "homekit.h"
#include "controller.h"
#include "controller_private.h"
#include <HomeSpan.h>
#include <sodium.h>
#include <HAP.h>
#include <mdns.h>
#include <esp_log.h>
#include <esp_random.h>
#if CONFIG_IDF_TARGET_ESP32C3
#include <esp_wifi.h>
#endif
#include <esp_timer.h>
#include <esp_app_desc.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>
#include <atomic>
#include <cstring>
#include <cstdio>
extern "C" {
#include "preset_plan.h"
}

namespace {
#if CONFIG_IDF_TARGET_ESP32C3
constexpr char ACCESSORY_NAME[]="OpenDDPM C3", HOST_NAME[]="openddpm-c3", FALLBACK_SERIAL[]="OpenDDPM-C3";
#else
constexpr char ACCESSORY_NAME[]="OpenDDPM Monitor", HOST_NAME[]="openddpm-esp32", FALLBACK_SERIAL[]="OpenDDPM-S3";
#endif
struct Observed { bool valid=false,cached=false; monitor_state state={}; uint16_t power=0; int64_t at=0; uint32_t epoch=0; char serial[64]={}; } observed;
QueueHandle_t samples;
SemaphoreHandle_t model_mutex;
cJSON *model_json=nullptr,*presets=nullptr;
std::atomic<bool> model_dirty{true},sample_now{true},paired{false};
std::atomic<unsigned> input_count{0};
char serial[64]={},qr[32]={},manual[11]={};
uint32_t selected=0,previous=0;
bool built=false;
std::string pending_request;
uint32_t pending_identifier=0;
int64_t rebuild_after=0;

MonitorCommand command(MonitorCommand::Operation operation){
    MonitorCommand c{};c.operation=operation;
    snprintf(c.request_id,sizeof c.request_id,"hap-%08lx-%08lx",(unsigned long)esp_random(),(unsigned long)esp_random());
    snprintf(c.serial,sizeof c.serial,"%s",serial);return c;
}
bool ok(cJSON *reply){return cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(reply,"ok"));}
void telemetry(void *){
    int64_t next=0;
    for(;;){
        if(sample_now.exchange(false)||esp_timer_get_time()>=next){
            MonitorCommand c{};c.operation=MonitorCommand::State;
            cJSON *reply=controller_request(c,4500);Observed value;
            cJSON *layout=cJSON_GetObjectItemCaseSensitive(reply,"layout");
            cJSON *main=cJSON_GetObjectItemCaseSensitive(reply,"main");
            cJSON *secondary=cJSON_GetObjectItemCaseSensitive(reply,"secondary");
            cJSON *power=cJSON_GetObjectItemCaseSensitive(reply,"power");
            cJSON *epoch=cJSON_GetObjectItemCaseSensitive(reply,"inputEpoch");
            const char *identity=cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(reply,"serial"));
            // A partially allocated reply must remain unavailable, not crash HAP.
            if(ok(reply)&&cJSON_IsNumber(layout)&&cJSON_IsNumber(main)&&cJSON_IsNumber(secondary)&&
               cJSON_IsNumber(power)&&cJSON_IsNumber(epoch)&&identity&&identity[0]){
                value.valid=true;value.at=esp_timer_get_time();
                value.cached=cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(reply,"cached"));
                value.state={(uint16_t)layout->valueint,(uint16_t)main->valueint,(uint16_t)secondary->valueint};
                value.power=power->valueint;
                value.epoch=epoch->valuedouble;
                snprintf(value.serial,sizeof value.serial,"%s",identity);
            }
            cJSON_Delete(reply);if(!value.at)value.at=esp_timer_get_time();xQueueOverwrite(samples,&value);next=esp_timer_get_time()+3000000;
        }
        vTaskDelay(pdMS_TO_TICKS(50));
    }
}
bool fresh(){return pending_request.empty()&&observed.valid&&observed.epoch==controller_input_generation()&&!controller_transitioning()&&!controller_ddc_paused()&&
    ((observed.cached&&controller_hdmi_quiet())||esp_timer_get_time()-observed.at<12000000);}
uint32_t matching(){
    if(!fresh())return 0;
    cJSON *row;
    // Keep a selected UUID when two presets describe the same physical state.
    cJSON_ArrayForEach(row,presets)if((uint32_t)cJSON_GetObjectItemCaseSensitive(row,"endpoint")->valueint==selected){
        monitor_state target={(uint16_t)cJSON_GetObjectItemCaseSensitive(row,"layout")->valueint,(uint16_t)cJSON_GetObjectItemCaseSensitive(row,"main")->valueint,(uint16_t)cJSON_GetObjectItemCaseSensitive(row,"secondary")->valueint};
        if(preset_state_matches(observed.state,target))return selected;
    }
    cJSON_ArrayForEach(row,presets){
        monitor_state target={(uint16_t)cJSON_GetObjectItemCaseSensitive(row,"layout")->valueint,(uint16_t)cJSON_GetObjectItemCaseSensitive(row,"main")->valueint,(uint16_t)cJSON_GetObjectItemCaseSensitive(row,"secondary")->valueint};
        if(preset_state_matches(observed.state,target))return cJSON_GetObjectItemCaseSensitive(row,"endpoint")->valueint;
    }
    return 0;
}
bool enqueue(const MonitorCommand &c,uint32_t identifier=0){
    // The monitor can take about 27 seconds to settle into D6=4.
    cJSON *reply=controller_begin(c,c.operation==MonitorCommand::Write&&c.code==0xd6?40000:15000);bool accepted=ok(reply);cJSON_Delete(reply);
    if(!accepted)return false;
    pending_request=c.request_id;pending_identifier=identifier;observed.valid=false;return true;
}
bool run(uint32_t identifier){
    cJSON *row;
    cJSON_ArrayForEach(row,presets)if((uint32_t)cJSON_GetObjectItemCaseSensitive(row,"endpoint")->valueint==identifier){
        auto c=command(MonitorCommand::ApplyPreset);c.preset_id=cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(row,"id"));return enqueue(c,identifier);
    }
    return false;
}
bool power(bool on){auto c=command(MonitorCommand::Write);c.code=0xd6;c.value=on?1:4;return enqueue(c);}
void finish_pending(){
    if(pending_request.empty())return;
    cJSON *reply=controller_poll(pending_request.c_str());
    if(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(reply,"queued"))){cJSON_Delete(reply);return;}
    if(ok(reply)&&cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(reply,"verified"))&&pending_identifier&&selected!=pending_identifier){previous=selected;selected=pending_identifier;}
    cJSON_Delete(reply);pending_request.clear();pending_identifier=0;observed.valid=false;sample_now=true;
}
struct Television : Service::Television {
    SpanCharacteristic *active,*identifier,*remote,*order;
    Television(){
        setPrimary();new Characteristic::ConfiguredName("Monitor");new Characteristic::SleepDiscoveryMode(1);
        active=new Characteristic::Active(0);identifier=new Characteristic::ActiveIdentifier(0);remote=new Characteristic::RemoteKey();order=new Characteristic::DisplayOrder();
    }
    boolean update() override {
        // HAP writes acknowledge acceptance; GET remains unavailable until fresh
        // physical telemetry confirms completion. Never block homeSpan.poll().
        bool accepted=true;
        if(active->updated()&&!active->getNewVal())accepted=power(false);
        else if(identifier->updated())accepted=run(identifier->getNewVal<uint32_t>());
        else if(remote->updated())accepted=remote->getNewVal()==9&&previous&&run(previous);
        else if(active->updated())accepted=power(true);
        if(!accepted)return false;
        active->setReadStatus(StatusCode::Unable);identifier->setReadStatus(StatusCode::Unable);
        return true;
    }
    int64_t matched_sample=-1;
    uint32_t matched_selection=0,match=0;
    void observedValues(){
        bool available=fresh();
        if(available && (matched_sample!=observed.at || matched_selection!=selected)){
            matched_sample=observed.at;
            match=matching();
            matched_selection=selected;
        }
        active->setReadStatus(available?StatusCode::OK:StatusCode::Unable);
        identifier->setReadStatus(available?StatusCode::OK:StatusCode::Unable);
        if(!available)return;
        if(active->getVal()!=int(observed.power==1))active->setVal(observed.power==1);
        if(identifier->getVal<uint32_t>()!=match)identifier->setVal(match);
        if(match&&selected!=match){previous=selected;selected=match;}
    }
} *tv=nullptr;
struct Input : Service::InputSource {
    SpanCharacteristic *current,*target;
    Input(cJSON *row){
        uint32_t identifier=cJSON_GetObjectItemCaseSensitive(row,"endpoint")->valueint;
        const char *name=cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(row,"name"));
        char label[65];size_t length=strlen(name);if(length>64){length=64;while(length&&((unsigned char)name[length]&0xc0)==0x80)--length;}
        memcpy(label,name,length);label[length]=0;
        new Characteristic::Identifier(identifier);new Characteristic::ConfiguredName(label);
        new Characteristic::InputSourceType(0);new Characteristic::IsConfigured(1);
        current=new Characteristic::CurrentVisibilityState(0);target=new Characteristic::TargetVisibilityState(0);
    }
    boolean update() override {if(target->updated())current->setVal(target->getNewVal());return true;}
};
bool rebuild(){
    auto c=command(MonitorCommand::GetPresets);cJSON *doc=controller_request(c);
    if(!ok(doc)){cJSON_Delete(doc);return false;}
    const char *bound=cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(doc,"serial"));
    if(bound&&bound[0])snprintf(serial,sizeof serial,"%s",bound);
    cJSON *rows=cJSON_GetObjectItemCaseSensitive(doc,"presets");
    if(cJSON_GetArraySize(rows)>100){ESP_LOGE("homekit_tv","At most 100 TV inputs are supported");cJSON_Delete(doc);return false;}
    cJSON *description=cJSON_CreateObject();
    auto *inputs=cJSON_DetachItemFromObjectCaseSensitive(doc,"presets");
    if(!description || !inputs || !cJSON_AddItemToObject(description,"inputs",inputs)){
        cJSON_Delete(inputs);cJSON_Delete(description);cJSON_Delete(doc);return false;
    }
    if(built)homeSpan.deleteAccessory(1);
    // The model owns its inputs. Only the HomeKit task uses this borrowed array.
    presets=inputs;
    new SpanAccessory(1);
    new Service::AccessoryInformation();new Characteristic::Identify();new Characteristic::Name(ACCESSORY_NAME);
    new Characteristic::Manufacturer("OpenDDPM");new Characteristic::Model("Dell U4025QW preset controller");
    new Characteristic::SerialNumber(serial[0]?serial:FALLBACK_SERIAL);new Characteristic::FirmwareRevision(esp_app_get_description()->version);
    homeSpan.resetIID(20);tv=new Television();
    cJSON_AddNumberToObject(description,"category",31);cJSON_AddStringToObject(description,"service","Television");
    cJSON_AddNumberToObject(description,"activeIID",tv->active->getIID());cJSON_AddNumberToObject(description,"activeIdentifierIID",tv->identifier->getIID());
    TLV8 order;cJSON *row;bool first=true;
    cJSON_ArrayForEach(row,presets){
        uint32_t identifier=cJSON_GetObjectItemCaseSensitive(row,"endpoint")->valueint;
        homeSpan.resetIID(100+identifier*16);auto *input=new Input(row);tv->addLink(input);
        if(!first)order.add(0);
        first=false;order.add(1,4,reinterpret_cast<uint8_t*>(&identifier));
        cJSON_AddNumberToObject(row,"serviceIID",input->getIID());cJSON_AddNumberToObject(row,"identifier",identifier);
    }
    tv->order->setTLV(order);
    if(built)homeSpan.updateDatabase();
    built=true;input_count=cJSON_GetArraySize(presets);
    xSemaphoreTake(model_mutex,portMAX_DELAY);cJSON_Delete(model_json);model_json=description;xSemaphoreGive(model_mutex);
    ESP_LOGI("homekit_tv","TV_MODEL_READY inputs=%u revision=%d",input_count.load(),cJSON_GetObjectItemCaseSensitive(doc,"revision")->valueint);
    cJSON_Delete(doc);sample_now=true;return true;
}
}
void homekit_start(){
    model_mutex=xSemaphoreCreateMutex();samples=xQueueCreate(1,sizeof(Observed));assert(model_mutex&&samples);
    homeSpan.setLogLevel(0).setSerialInputDisable(true).setPortNum(5556).setHostNameSuffix("");
    homeSpan.setWifiCredentials(WIFI_SSID,WIFI_PASSWORD);homeSpan.setPairingCode(HOMEKIT_PIN);homeSpan.setQRID(HOMEKIT_SETUP_ID);
#if CONFIG_IDF_TARGET_ESP32C3
    homeSpan.setWifiBegin([](const char *ssid,const char *password){
        WiFi.mode(WIFI_STA);
        // C3 SuperMini RF trial: apply before authentication, on each retry.
        esp_err_t result=esp_wifi_set_max_tx_power(34); // quarter-dBm: 8.5 dBm
        ESP_LOGI("homekit_tv","C3_WIFI_TX_POWER limit_qdbm=34 result=%s",esp_err_to_name(result));
        WiFi.begin(ssid,password);
    });
#endif
    homeSpan.setPairCallback([](boolean value){paired=value;});
    homeSpan.setConnectionCallback([](int){web_start();mdns_service_add("OpenDDPM Controller","_http","_tcp",80,nullptr,0);ESP_LOGI("homekit_tv","HOMEKIT_NETWORK_READY");});
    homeSpan.begin(Category::Television,ACCESSORY_NAME,HOST_NAME,"U4025QW");
    HapQR generator;snprintf(qr,sizeof qr,"%s",generator.get(strtoul(HOMEKIT_PIN,nullptr,10),HOMEKIT_SETUP_ID,31));
    snprintf(manual,sizeof manual,"%.3s-%.2s-%.3s",HOMEKIT_PIN,&HOMEKIT_PIN[3],&HOMEKIT_PIN[5]);
    homeSpan.setGetCharacteristicsCallback([](const char *){if(tv)tv->observedValues();});
    model_dirty=!rebuild();
    assert(xTaskCreate(telemetry,"homekit_state",6144,nullptr,4,nullptr)==pdPASS);
}
void homekit_tick(){
    if(esp_timer_get_time()>=rebuild_after&&model_dirty.exchange(false)){
        if(!rebuild()){model_dirty=true;rebuild_after=esp_timer_get_time()+1000000;}
    }
    finish_pending();
    Observed next;if(xQueueReceive(samples,&next,0)==pdTRUE&&next.at>=observed.at){
        // Telemetry may discover a monitor, but HomeKit stays bound to the
        // preset document's identity just like mutating owner-queue commands.
        if(!serial[0]||strcmp(next.serial,serial))next.valid=false;
        observed=next;
    }
    if(tv)tv->observedValues();
    paired=HAPClient::nAdminControllers()>0;
}
cJSON *homekit_pairing(){
    cJSON *reply=cJSON_CreateObject();cJSON_AddBoolToObject(reply,"ok",built);cJSON_AddBoolToObject(reply,"queued",built);
    cJSON_AddStringToObject(reply,"protocol","homekit");cJSON_AddStringToObject(reply,"qrCode",qr);cJSON_AddStringToObject(reply,"manualCode",manual);
    char id[18];memcpy(id,HAPClient::accessory.ID,17);id[17]=0;
    cJSON_AddStringToObject(reply,"accessoryID",id);
    cJSON_AddBoolToObject(reply,"paired",paired.load());return reply;
}
cJSON *homekit_model(){xSemaphoreTake(model_mutex,portMAX_DELAY);cJSON *copy=cJSON_Duplicate(model_json,true);xSemaphoreGive(model_mutex);return copy;}
unsigned homekit_inputs_count(){return input_count.load();}
bool homekit_is_paired(){return paired.load();}
// Compatibility callbacks from the shared controller; no Matter stack is linked.
void matter_presets_changed(){model_dirty=true;}
void matter_preset_finished(const char *,bool){sample_now=true;}
