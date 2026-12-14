#include <map>
#include <string>
#include <cstring>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include "nvs.h"
std::map<std::string,std::string> flash;
bool fail_write=false;
int changes=0;
long allocations_left=-1;
void *allocate(size_t n){if(allocations_left==0)return nullptr;if(allocations_left>0)--allocations_left;return malloc(n);}
esp_err_t nvs_flash_init_partition(const char*){return ESP_OK;}
esp_err_t nvs_open_from_partition(const char*,const char*,int,nvs_handle_t*h){*h=1;return ESP_OK;}
esp_err_t nvs_get_blob(nvs_handle_t,const char*k,void*out,size_t*n){
 auto it=flash.find(k);if(it==flash.end())return ESP_ERR_NVS_NOT_FOUND;
 if(out){if(*n<it->second.size())return ESP_FAIL;memcpy(out,it->second.data(),it->second.size());}*n=it->second.size();return ESP_OK;
}
esp_err_t nvs_get_str(nvs_handle_t h,const char*k,char*out,size_t*n){return nvs_get_blob(h,k,out,n);}
esp_err_t nvs_set_blob(nvs_handle_t,const char*k,const void*p,size_t n){if(fail_write)return ESP_FAIL;flash[k]=std::string((const char*)p,n);return ESP_OK;}
esp_err_t nvs_commit(nvs_handle_t){return ESP_OK;}
void matter_presets_changed(){changes++;}
#include "../../firmware/monitor-controller/controller/main/presets.cpp"
MonitorCommand put(unsigned count,unsigned revision){
 MonitorCommand c{};c.operation=MonitorCommand::PutPresets;c.revision=revision;
 cJSON *d=cJSON_CreateObject();cJSON_AddStringToObject(d,"serial","TEST");auto *rows=cJSON_AddArrayToObject(d,"presets");
 for(unsigned i=0;i<count;i++){auto *r=cJSON_CreateObject();char id[40];snprintf(id,sizeof id,"00000000-0000-0000-0000-%012u",i+1);
 cJSON_AddStringToObject(r,"id",id);cJSON_AddStringToObject(r,"name",std::string(256,'x').c_str());
 cJSON_AddNumberToObject(r,"layout",0);cJSON_AddNumberToObject(r,"main",15);cJSON_AddNumberToObject(r,"secondary",25);cJSON_AddItemToArray(rows,r);}
 char *text=cJSON_PrintUnformatted(d);c.document=text;cJSON_free(text);cJSON_Delete(d);return c;
}
bool success(cJSON*r){bool yes=cJSON_IsTrue(cJSON_GetObjectItem(r,"ok"));cJSON_Delete(r);return yes;}
int main(){
 const std::string legacy=R"({"version":1,"revision":3,"serial":"TEST","presets":[],"endpointMap":{"aaaaaaaa-aaaa-aaaa-aaaa-aaaaaaaaaaaa":3},"nextEndpoint":4})";
 flash["document"]=legacy+std::string(1,'\0');presets_init();assert(flash["document_v2"]==flash["document"]);
 assert(success(presets_put(put(100,3))));assert(flash["document_v2"].size()>4000);assert(changes==1);
 auto *saved=presets_get();assert(cJSON_GetArraySize(cJSON_GetObjectItem(saved,"presets"))==100);
 assert(cJSON_GetObjectItem(cJSON_GetObjectItem(saved,"endpointMap"),"aaaaaaaa-aaaa-aaaa-aaaa-aaaaaaaaaaaa")->valueint==3);cJSON_Delete(saved);
 auto persisted=flash["document_v2"];presets_init();assert(success(presets_get()));assert(flash["document_v2"]==persisted);
 fail_write=true;assert(!success(presets_put(put(7,4))));assert(flash["document_v2"]==persisted);assert(changes==1);
 fail_write=false;assert(!success(presets_put(put(7,3))));assert(success(presets_put(put(7,4))));
 // Inject allocation failure through every construction stage; no partial
 // document may replace the valid in-memory or committed configuration.
 auto candidate=put(8,5);cJSON_Hooks hooks{allocate,free};cJSON_InitHooks(&hooks);
 for(int i=0;i<260;i++){
   auto before=flash["document_v2"];allocations_left=i;auto *reply=presets_put(candidate);cJSON_Delete(reply);allocations_left=-1;
   assert(valid_document(document));
   auto *stored=cJSON_Parse(flash["document_v2"].c_str());assert(valid_document(stored));cJSON_Delete(stored);
   if(flash["document_v2"]!=before){candidate.revision++;}
 }
 cJSON_InitHooks(nullptr);
 // Routes survive a shared disable and a restart. Omitting the optional fields preserves them.
 auto changeWake=[](bool enabled) {
   auto change=put(1,cJSON_GetObjectItem(document,"revision")->valueint);
   auto *payload=cJSON_Parse(change.document.c_str());cJSON_AddBoolToObject(payload,"wakeEnabled",enabled);
   auto *routes=cJSON_AddObjectToObject(payload,"wakeInputs");cJSON_AddStringToObject(routes,"dp","AA:BB:CC:DD:EE:FF");
   char *encoded=cJSON_PrintUnformatted(payload);change.document=encoded;cJSON_free(encoded);cJSON_Delete(payload);
   assert(success(presets_put(change)));
 };
 changeWake(false);presets_init();char route[18];presets_wake_route("dp",route);assert(!route[0]);
 auto *disabled=presets_get();assert(cJSON_IsFalse(cJSON_GetObjectItem(disabled,"wakeEnabled")));
 assert(cJSON_GetObjectItem(cJSON_GetObjectItem(disabled,"wakeInputs"),"dp"));cJSON_Delete(disabled);
 assert(success(presets_put(put(1,cJSON_GetObjectItem(document,"revision")->valueint))));
 presets_wake_route("dp",route);assert(!route[0]);changeWake(true);presets_wake_route("dp",route);assert(!strcmp(route,"AA:BB:CC:DD:EE:FF"));
 // A corrupt v2 is never silently replaced by the stale legacy document.
 flash["document_v2"]="broken";presets_init();assert(!success(presets_get()));assert(flash["document"]==legacy+std::string(1,'\0'));
 puts("PASS: actual preset store migrates legacy, persists 100 long names, preserves tombstones, rejects stale revisions and retains prior data on write failure");
}
