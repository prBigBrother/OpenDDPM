#include "matter_presets.h"
#include "controller.h"
#include <platform/CHIPDeviceLayer.h>
#include <nvs.h>
#include <esp_random.h>
#include <esp_log.h>
#include <atomic>
#include <cstring>
#include <cstdio>
// SDK 1.5.1 internal counter loader. The adapter is deliberately confined here.
namespace esp_matter::node { esp_err_t read_min_unused_endpoint_id(); }
namespace {
using namespace esp_matter;
node_t *root;
endpoint_t *aggregator;
char monitor_serial[64]={};
bool changing;
std::atomic<unsigned> count{0};
struct Slot { endpoint_t *endpoint=nullptr; char uuid[37]={}; char label[33]={}; bool busy=false; } slots[100];
void label_copy(char out[33],const char *name) {
    size_t n=strlen(name);if(n>32){n=32;while(n&&((unsigned char)name[n]&0xc0)==0x80)--n;}
    memcpy(out,name,n);out[n]=0;
}
bool reserve_ids(uint16_t next) {
    nvs_handle_t handle;
    if(nvs_open_from_partition(ESP_MATTER_NVS_PART_NAME,"esp_matter_kvs",NVS_READWRITE,&handle)!=ESP_OK)return false;
    uint16_t old=3;nvs_get_u16(handle,"min_uu_ep_id",&old);
    esp_err_t result=nvs_set_u16(handle,"min_uu_ep_id",old>next?old:next);
    if(result==ESP_OK)result=nvs_commit(handle);
    nvs_close(handle);
    return result==ESP_OK&&node::read_min_unused_endpoint_id()==ESP_OK;
}
void reconcile(intptr_t) {
    if(!root)return;
    MonitorCommand command{};command.operation=MonitorCommand::GetPresets;
    cJSON *doc=controller_request(command);
    cJSON *rows=cJSON_GetObjectItemCaseSensitive(doc,"presets");
    cJSON *next=cJSON_GetObjectItemCaseSensitive(doc,"nextEndpoint");
    if(!cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(doc,"ok"))||!cJSON_IsNumber(next)||!reserve_ids(next->valueint)){cJSON_Delete(doc);return;}
    const char *serial=cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(doc,"serial"));
    if(serial)snprintf(monitor_serial,sizeof monitor_serial,"%s",serial);
    changing=true;
    for(auto &slot:slots)if(slot.endpoint) {
        bool exists=false;cJSON *row;
        cJSON_ArrayForEach(row,rows)if(!strcmp(slot.uuid,cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(row,"id"))))exists=true;
        if(!exists&&!slot.busy){endpoint::destroy(root,slot.endpoint);slot=Slot{};}
    }
    cJSON *row;
    cJSON_ArrayForEach(row,rows) {
        const char *uuid=cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(row,"id"));
        const char *name=cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(row,"name"));
        uint16_t id=cJSON_GetObjectItemCaseSensitive(row,"endpoint")->valueint;
        Slot *slot=nullptr;
        for(auto &candidate:slots)if(candidate.endpoint&&!strcmp(candidate.uuid,uuid)){slot=&candidate;break;}
        if(slot) {
            char label[33];label_copy(label,name);
            if(strcmp(slot->label,label)) {
                auto value=esp_matter_char_str(label,strlen(label));
                attribute::update(id,0x39,5,&value);snprintf(slot->label,sizeof slot->label,"%s",label);
            }
            continue;
        }
        for(auto &candidate:slots)if(!candidate.endpoint){slot=&candidate;break;}
        if(!slot)continue;
        snprintf(slot->uuid,sizeof slot->uuid,"%s",uuid);label_copy(slot->label,name);
        endpoint::bridged_node::config_t bridge;
        auto *ep=endpoint::bridged_node::resume(root,&bridge,ENDPOINT_FLAG_DESTROYABLE,id,slot);
        if(!ep){*slot=Slot{};continue;}
        endpoint::on_off_light::config_t light;light.on_off.on_off=false;
        bool ok=endpoint::on_off_light::add(ep,&light)==ESP_OK&&endpoint::set_parent_endpoint(ep,aggregator)==ESP_OK;
        auto *cluster=cluster::get(id,0x39);
        ok=ok&&cluster::bridged_device_basic_information::attribute::create_node_label(cluster,slot->label,strlen(slot->label));
        char unique[33];size_t n=0;for(const char *p=uuid;*p;p++)if(*p!='-')unique[n++]=*p;unique[n]=0;
        // Mandatory UniqueID already exists in this SDK; update instead of duplicating it.
        auto unique_value=esp_matter_char_str(unique,32);attribute::set_val(attribute::get(id,0x39,0x12),&unique_value);
        ok=ok&&endpoint::enable(ep)==ESP_OK;
        if(ok){
            auto label_value=esp_matter_char_str(slot->label,strlen(slot->label));attribute::update(id,0x39,5,&label_value);
            auto off=esp_matter_bool(false);attribute::update(id,6,0,&off);
            slot->endpoint=ep;ESP_LOGI("matter_presets","PRESET_ENDPOINT_READY id=%u name=%s",id,slot->label);}
        else {endpoint::destroy(root,ep);*slot=Slot{};}
    }
    unsigned live=0;for(auto &slot:slots)if(slot.endpoint)live++;count.store(live);
    ESP_LOGI("matter_presets","PRESETS_READY count=%u revision=%d",live,cJSON_GetObjectItemCaseSensitive(doc,"revision")->valueint);
    changing=false;cJSON_Delete(doc);
}
struct Finished { char uuid[37]; bool ok; };
void finished(intptr_t arg) {
    auto *result=reinterpret_cast<Finished*>(arg);changing=true;
    for(auto &slot:slots)if(slot.endpoint&&!strcmp(slot.uuid,result->uuid)) {
        slot.busy=false;auto value=esp_matter_bool(false);attribute::update(endpoint::get_id(slot.endpoint),6,0,&value);
        ESP_LOGI("matter_presets","PRESET_ACTION_FINISHED id=%u verified=%d",endpoint::get_id(slot.endpoint),result->ok);
    }
    changing=false;delete result;
    // Also completes a deletion postponed while this action was executing.
    reconcile(0);
}
}
void matter_presets_init(esp_matter::node_t *node,esp_matter::endpoint_t *parent) {root=node;aggregator=parent;matter_presets_changed();}
void matter_presets_changed() {if(root)chip::DeviceLayer::PlatformMgr().ScheduleWork(reconcile);}
unsigned matter_presets_count(){return count.load();}
void matter_preset_finished(const char *id,bool ok) {
    auto *result=new(std::nothrow)Finished;if(!result)return;
    snprintf(result->uuid,sizeof result->uuid,"%s",id);result->ok=ok;
    if(chip::DeviceLayer::PlatformMgr().ScheduleWork(finished,reinterpret_cast<intptr_t>(result))!=CHIP_NO_ERROR)delete result;
}
esp_err_t matter_presets_attribute(esp_matter::attribute::callback_type_t type,uint16_t id,uint32_t cluster,uint32_t attribute,esp_matter_attr_val_t *value) {
    if(changing||type!=esp_matter::attribute::PRE_UPDATE||cluster!=6||attribute!=0)return ESP_OK;
    for(auto &slot:slots)if(slot.endpoint&&esp_matter::endpoint::get_id(slot.endpoint)==id) {
        if(!value->val.b)return ESP_OK;
        if(slot.busy)return ESP_ERR_INVALID_STATE;
        MonitorCommand command{};command.operation=MonitorCommand::ApplyPreset;command.preset_id=slot.uuid;
        snprintf(command.request_id,sizeof command.request_id,"matter-%08lx-%08lx",(unsigned long)esp_random(),(unsigned long)esp_random());
        snprintf(command.serial,sizeof command.serial,"%s",monitor_serial);
        if(!command.serial[0]||!controller_enqueue(command))return ESP_FAIL;
        slot.busy=true;return ESP_OK;
    }
    return ESP_OK;
}
