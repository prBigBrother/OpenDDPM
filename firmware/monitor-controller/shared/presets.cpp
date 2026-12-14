#include "presets.h"
#include <nvs_flash.h>
#include <nvs.h>
#include <cmath>
#include <cstring>
#include <cctype>
#include <mutex>
#include <esp_log.h>
extern "C" {
#include "preset_plan.h"
}
namespace {
std::recursive_mutex store_mutex;
nvs_handle_t storage;
constexpr size_t MAX_DOCUMENT = 65536;
constexpr char BLOB_KEY[] = "document_v2";
cJSON *document;
const char *failure = "preset_store_unavailable";
cJSON *error(const char *message) {
    cJSON *r=cJSON_CreateObject(); cJSON_AddBoolToObject(r,"ok",false); cJSON_AddStringToObject(r,"error",message); return r;
}
bool number(const cJSON *o,const char *key,int max,int &out) {
    const cJSON *v=cJSON_GetObjectItemCaseSensitive(o,key);
    if(!cJSON_IsNumber(v)||!std::isfinite(v->valuedouble)||v->valuedouble<0||v->valuedouble>max||std::floor(v->valuedouble)!=v->valuedouble)return false;
    out=v->valueint;return true;
}
std::string uuid(const char *s) {
    if(!s||strlen(s)!=36)return {};
    std::string result(s);
    for(size_t i=0;i<36;i++) {
        if(i==8||i==13||i==18||i==23) {if(s[i]!='-')return {};}
        else if(!isxdigit((unsigned char)s[i]))return {};
        result[i]=tolower((unsigned char)s[i]);
    }
    return result;
}
bool valid_presets(const cJSON *list) {
    if(!cJSON_IsArray(list)||cJSON_GetArraySize(list)>100)return false;
    cJSON *row;
    cJSON_ArrayForEach(row,list) {
        const char *name=cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(row,"name"));
        auto id=uuid(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(row,"id")));
        int mode,main,sub;
        if(id.empty()||!name||!strlen(name)||strlen(name)>256||!number(row,"layout",255,mode)||!number(row,"main",255,main)||!number(row,"secondary",255,sub)||
            !preset_state_valid({(uint16_t)mode,(uint16_t)main,(uint16_t)sub}))return false;
        bool visible=false;
        for(const unsigned char *p=(const unsigned char*)name;*p;p++){if(*p<32||*p==127)return false;if(*p>32)visible=true;}
        if(!visible)return false;
        for(cJSON *prior=list->child;prior!=row;prior=prior->next)
            if(uuid(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(prior,"id")))==id)return false;
    }
    return true;
}
bool valid_document(const cJSON *doc) {
    int version,revision,next;
    const char *serial=cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(doc,"serial"));
    cJSON *map=cJSON_GetObjectItemCaseSensitive(doc,"endpointMap");
    if(!number(doc,"version",1,version)||version!=1||!number(doc,"revision",2147483646,revision)||
       !number(doc,"nextEndpoint",65534,next)||next<3||!serial||strlen(serial)>63||
       !cJSON_IsObject(map)||!valid_presets(cJSON_GetObjectItemCaseSensitive(doc,"presets")))return false;
    cJSON *entry;
    cJSON_ArrayForEach(entry,map) {
        if(uuid(entry->string).empty()||!cJSON_IsNumber(entry)||entry->valuedouble!=floor(entry->valuedouble)||entry->valueint<3||entry->valueint>=next)return false;
        for(cJSON *prior=map->child;prior!=entry;prior=prior->next)if(prior->valueint==entry->valueint)return false;
    }
    cJSON *row;
    cJSON_ArrayForEach(row,cJSON_GetObjectItemCaseSensitive(doc,"presets")) {
        auto id=uuid(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(row,"id")));
        int ep;
        if(!number(row,"endpoint",65533,ep)||!cJSON_GetObjectItemCaseSensitive(map,id.c_str())||
           ep!=cJSON_GetObjectItemCaseSensitive(map,id.c_str())->valueint)return false;
    }
    return true;
}
}
void presets_init() {
    std::lock_guard<std::recursive_mutex> lock(store_mutex);
    cJSON_Delete(document);document=nullptr;
    if(nvs_flash_init_partition("storage")!=ESP_OK||nvs_open_from_partition("storage","presets",NVS_READWRITE,&storage)!=ESP_OK)return;
    // The versioned key holds a blob, not an NVS string (limited to 4000 bytes).
    // Keep the legacy key intact for recovery; prefer v2 once it exists.
    size_t size=0;esp_err_t result=nvs_get_blob(storage,BLOB_KEY,nullptr,&size);
    bool legacy=result==ESP_ERR_NVS_NOT_FOUND;
    if(legacy)result=nvs_get_str(storage,"document",nullptr,&size);
    if(result==ESP_ERR_NVS_NOT_FOUND) {
        document=cJSON_Parse("{\"version\":1,\"revision\":0,\"serial\":\"\",\"presets\":[],\"endpointMap\":{},\"nextEndpoint\":3}");return;
    }
    if(result!=ESP_OK||!size||size>MAX_DOCUMENT){failure="preset_store_corrupt";return;}
    std::string data(size,'\0');
    result=legacy?nvs_get_str(storage,"document",data.data(),&size):nvs_get_blob(storage,BLOB_KEY,data.data(),&size);
    if(result!=ESP_OK)return;
    document=cJSON_ParseWithLengthOpts(data.data(),size,nullptr,true);
    if(!valid_document(document)){cJSON_Delete(document);document=nullptr;failure="preset_store_corrupt";return;}
    // Migration is non-destructive and retried on the next save if storage is full.
    if(legacy&&nvs_set_blob(storage,BLOB_KEY,data.data(),size)==ESP_OK)nvs_commit(storage);
}
bool presets_bound_to(const char *serial) {
    std::lock_guard<std::recursive_mutex> lock(store_mutex);
    const char *bound=cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(document,"serial"));
    return bound && *bound && serial && !strcmp(serial,bound);
}
void presets_wake_route(const char *input, char (&address)[18]) {
    std::lock_guard<std::recursive_mutex> lock(store_mutex);
    address[0]=0;
    if(cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(document,"wakeEnabled")))return;
    auto routes=cJSON_GetObjectItemCaseSensitive(document,"wakeInputs");
    const char *route=cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(routes,input));
    if(route && strlen(route)==17)memcpy(address,route,18);
}
cJSON *presets_get() {
    std::lock_guard<std::recursive_mutex> lock(store_mutex);
    if(!document)return error(failure);
    cJSON *r=cJSON_Duplicate(document,true);cJSON_AddBoolToObject(r,"ok",true);
    if(!cJSON_GetObjectItemCaseSensitive(r,"wakeEnabled"))cJSON_AddBoolToObject(r,"wakeEnabled",true);
    return r;
}
cJSON *presets_find(const char *id) {
    std::lock_guard<std::recursive_mutex> lock(store_mutex);
    if(!document)return nullptr;
    auto key=uuid(id);cJSON *row;
    cJSON_ArrayForEach(row,cJSON_GetObjectItemCaseSensitive(document,"presets"))
        if(key==cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(row,"id")))return cJSON_Duplicate(row,true);
    return nullptr;
}
cJSON *presets_put(const MonitorCommand &command) {
    std::lock_guard<std::recursive_mutex> lock(store_mutex);
    if(!document)return error(failure);
    if(command.revision>=2147483646)return error("revision_exhausted");
    if(command.revision!=(uint32_t)cJSON_GetObjectItemCaseSensitive(document,"revision")->valueint)return error("revision_conflict");
    cJSON *input=cJSON_Parse(command.document.c_str());
    cJSON *list=cJSON_GetObjectItemCaseSensitive(input,"presets");
    const char *serial=cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(input,"serial"));
    if(!serial||!serial[0]||strlen(serial)>63||!valid_presets(list)){cJSON_Delete(input);return error("invalid_presets");}
    cJSON *wake=cJSON_GetObjectItemCaseSensitive(input,"wakeInputs");
    auto enabled=cJSON_GetObjectItemCaseSensitive(input,"wakeEnabled");
    if(enabled && (!wake || !cJSON_IsBool(enabled))){cJSON_Delete(input);return error("invalid_wake_inputs");}
    if(wake){
        bool valid=cJSON_IsObject(wake)&&cJSON_GetArraySize(wake)<=3;cJSON *entry;
        cJSON_ArrayForEach(entry,wake){
            const char *address=cJSON_GetStringValue(entry);
            if(!entry->string||(strcmp(entry->string,"dp")&&strcmp(entry->string,"hdmi")&&strcmp(entry->string,"thunderbolt"))||!address||strlen(address)!=17){valid=false;break;}
            for(unsigned i=0;i<17;i++)if(i%3==2?address[i]!=':':!isxdigit((unsigned char)address[i]))valid=false;
        }
        if(!valid){cJSON_Delete(input);return error("invalid_wake_inputs");}
    }
    cJSON *next=cJSON_Duplicate(document,true);
    if(!next){cJSON_Delete(input);return error("out_of_memory");}
    cJSON *map=cJSON_GetObjectItemCaseSensitive(next,"endpointMap");
    int endpoint=cJSON_GetObjectItemCaseSensitive(next,"nextEndpoint")->valueint;
    cJSON *rows=cJSON_CreateArray(),*row;
    if(!rows){cJSON_Delete(next);cJSON_Delete(input);return error("out_of_memory");}
    cJSON_ArrayForEach(row,list) {
        auto id=uuid(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(row,"id")));
        cJSON *existing=cJSON_GetObjectItemCaseSensitive(map,id.c_str());
        if(!existing) {
            if(endpoint>=65534){cJSON_Delete(rows);cJSON_Delete(next);cJSON_Delete(input);return error("endpoint_ids_exhausted");}
            existing=cJSON_AddNumberToObject(map,id.c_str(),endpoint++);
        }
        cJSON *copy=cJSON_CreateObject();
        bool complete=copy&&existing&&cJSON_AddStringToObject(copy,"id",id.c_str());
        complete=complete&&cJSON_AddStringToObject(copy,"name",cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(row,"name")));
        for(const char *key:{"layout","main","secondary"})complete=complete&&cJSON_AddNumberToObject(copy,key,cJSON_GetObjectItemCaseSensitive(row,key)->valueint);
        complete=complete&&cJSON_AddNumberToObject(copy,"endpoint",existing->valueint);
        if(!complete||!cJSON_AddItemToArray(rows,copy)){cJSON_Delete(copy);cJSON_Delete(rows);cJSON_Delete(next);cJSON_Delete(input);return error("out_of_memory");}
    }
    auto replace=[&](const char *key,cJSON *value){
        if(!value)return false;
        if(cJSON_ReplaceItemInObject(next,key,value))return true;
        cJSON_Delete(value);return false;
    };
    bool complete=replace("presets",rows)&&replace("serial",cJSON_CreateString(serial))&&
        replace("nextEndpoint",cJSON_CreateNumber(endpoint))&&replace("revision",cJSON_CreateNumber(command.revision+1));
    if(enabled && complete){
        cJSON_DeleteItemFromObjectCaseSensitive(next,"wakeEnabled");
        complete=cJSON_AddBoolToObject(next,"wakeEnabled",cJSON_IsTrue(enabled))!=nullptr;
    }
    if(wake&&complete){
        cJSON *copy=cJSON_Duplicate(wake,true);
        if(!copy)complete=false;
        else {cJSON_DeleteItemFromObjectCaseSensitive(next,"wakeInputs");
            if(!cJSON_AddItemToObject(next,"wakeInputs",copy)){cJSON_Delete(copy);complete=false;}}
    }
    cJSON_Delete(input);
    if(!complete||!valid_document(next)){cJSON_Delete(next);return error("out_of_memory");}
    char *encoded=cJSON_PrintUnformatted(next);
    size_t length=encoded?strlen(encoded)+1:0;
    esp_err_t saved=length&&length<=MAX_DOCUMENT?nvs_set_blob(storage,BLOB_KEY,encoded,length):ESP_ERR_NO_MEM;
    if(saved==ESP_OK)saved=nvs_commit(storage);
    // Check the committed representation before publishing the new revision.
    if(saved==ESP_OK){
        size_t size=0;saved=nvs_get_blob(storage,BLOB_KEY,nullptr,&size);
        if(saved==ESP_OK&&size==length){std::string check(size,'\0');saved=nvs_get_blob(storage,BLOB_KEY,check.data(),&size);
            if(saved==ESP_OK&&memcmp(check.data(),encoded,length))saved=ESP_FAIL;
        }else saved=ESP_FAIL;
    }
    cJSON_free(encoded);
    if(saved!=ESP_OK){cJSON_Delete(next);return error("preset_store_write_failed");}
    cJSON_Delete(document);document=next;matter_presets_changed();return presets_get();
}
