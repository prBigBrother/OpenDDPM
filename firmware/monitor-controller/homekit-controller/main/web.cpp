#include "controller.h"
#include "hdmi_settings.h"
#include "cec.h"
#include "homekit.h"
#include "wake.h"
#include "indicator.h"
#include <esp_heap_caps.h>
#include <esp_timer.h>
#include "controller_private.h"
#include <cmath>
#include <cstring>
#include <cstdio>
#include <string>
#include <utility>
#include <atomic>
#include <new>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/queue.h>
#include <esp_app_desc.h>
#include <esp_system.h>
#include <esp_http_server.h>
#include <esp_log.h>

namespace {
httpd_handle_t server;
bool authorized(httpd_req_t *request)
{
    char provided[160] = {}, expected[160];
    snprintf(expected, sizeof expected, "Bearer %s", API_TOKEN);
    if (httpd_req_get_hdr_value_str(request, "Authorization", provided, sizeof provided) != ESP_OK) return false;
    unsigned difference = 0;
    for (size_t i = 0; i < sizeof provided; ++i) difference |= (unsigned char)provided[i] ^ (unsigned char)(i < strlen(expected) ? expected[i] : 0);
    return !difference;
}

esp_err_t json_response(httpd_req_t *request, cJSON *value)
{
    if (!value) return httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR, "out_of_memory");
    char *text = cJSON_PrintUnformatted(value);
    cJSON_Delete(value);
    if (!text) return httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR, "out_of_memory");
    httpd_resp_set_type(request, "application/json");
    httpd_resp_set_hdr(request, "Cache-Control", "no-store");
    esp_err_t result = httpd_resp_send(request, text, HTTPD_RESP_USE_STRLEN);
    cJSON_free(text);
    return result;
}

bool integer(cJSON *object, const char *name, int maximum, int &value)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(object, name);
    if (!cJSON_IsNumber(item) || !std::isfinite(item->valuedouble) ||
        item->valuedouble != std::floor(item->valuedouble) || item->valuedouble < 0 || item->valuedouble > maximum) return false;
    value = (int)item->valuedouble;
    return true;
}

bool uuid(const char *text)
{
    if (!text || strlen(text) != 36) return false;
    for (size_t i = 0; i < 36; ++i) {
        if (i == 8 || i == 13 || i == 18 || i == 23) { if (text[i] != '-') return false; }
        else if (!((text[i] >= '0' && text[i] <= '9') || (text[i] >= 'a' && text[i] <= 'f') || (text[i] >= 'A' && text[i] <= 'F'))) return false;
    }
    return true;
}

esp_err_t hdmi_cec(httpd_req_t *request) {
    if(!authorized(request))return httpd_resp_send_err(request,HTTPD_401_UNAUTHORIZED,"unauthorized");
    if(request->method==HTTP_PUT) {
        if(request->content_len<=0||request->content_len>128)return httpd_resp_send_err(request,HTTPD_400_BAD_REQUEST,"invalid_body_size");
        char body[129]={};size_t used=0;
        while(used<request->content_len){int n=httpd_req_recv(request,body+used,request->content_len-used);if(n<=0)return httpd_resp_send_err(request,HTTPD_400_BAD_REQUEST,"incomplete_body");used+=n;}
        cJSON *input=cJSON_ParseWithLengthOpts(body,used+1,nullptr,true);
        int version=0;const cJSON *setting=cJSON_GetObjectItemCaseSensitive(input,"enabled");
        bool valid=cJSON_IsObject(input)&&cJSON_GetArraySize(input)==2&&integer(input,"version",1,version)&&version==1&&cJSON_IsBool(setting);
        bool enabled=cJSON_IsTrue(setting);cJSON_Delete(input);
        if(!valid)return httpd_resp_send_err(request,HTTPD_400_BAD_REQUEST,"invalid_request");
        if(const char *error=cec_configure(enabled))return httpd_resp_send_err(request,HTTPD_500_INTERNAL_SERVER_ERROR,error);
    }
    return json_response(request,cec_status());
}

esp_err_t silent_hdmi(httpd_req_t *request) {
    if(!authorized(request))return httpd_resp_send_err(request,HTTPD_401_UNAUTHORIZED,"unauthorized");
    if(request->method==HTTP_PUT){
        if(request->content_len<=0||request->content_len>96)return httpd_resp_send_err(request,HTTPD_400_BAD_REQUEST,"invalid_body_size");
        char body[97]={};size_t used=0;
        while(used<request->content_len){int n=httpd_req_recv(request,body+used,request->content_len-used);if(n<=0)return httpd_resp_send_err(request,HTTPD_400_BAD_REQUEST,"incomplete_body");used+=n;}
        cJSON *input=cJSON_ParseWithLengthOpts(body,used+1,nullptr,true);
        const cJSON *enabled=cJSON_GetObjectItemCaseSensitive(input,"enabled");int version=0;
        bool valid=cJSON_IsObject(input)&&cJSON_GetArraySize(input)==2&&integer(input,"version",1,version)&&version==1&&cJSON_IsBool(enabled);
        bool value=cJSON_IsTrue(enabled);cJSON_Delete(input);
        if(!valid)return httpd_resp_send_err(request,HTTPD_400_BAD_REQUEST,"invalid_request");
        if(const char *error=silent_hdmi_configure(value))return httpd_resp_send_err(request,HTTPD_500_INTERNAL_SERVER_ERROR,error);
    }
    cJSON *reply=cJSON_CreateObject();cJSON_AddBoolToObject(reply,"ok",true);cJSON_AddNumberToObject(reply,"version",1);
    cJSON_AddBoolToObject(reply,"enabled",silent_hdmi_enabled());cJSON_AddBoolToObject(reply,"active",controller_hdmi_quiet());
    return json_response(request,reply);
}

esp_err_t diagnostic_ddc(httpd_req_t *request) {
    if(!authorized(request))return httpd_resp_send_err(request,HTTPD_401_UNAUTHORIZED,"unauthorized");
    if(request->method==HTTP_PUT){
        if(request->content_len<=0||request->content_len>96)return httpd_resp_send_err(request,HTTPD_400_BAD_REQUEST,"invalid_body_size");
        char body[97]={};size_t used=0;
        while(used<request->content_len){int n=httpd_req_recv(request,body+used,request->content_len-used);if(n<=0)return httpd_resp_send_err(request,HTTPD_400_BAD_REQUEST,"incomplete_body");used+=n;}
        cJSON *input=cJSON_ParseWithLengthOpts(body,used+1,nullptr,true);
        const cJSON *paused=cJSON_GetObjectItemCaseSensitive(input,"paused");int version=0;
        bool valid=cJSON_IsObject(input)&&cJSON_GetArraySize(input)==2&&integer(input,"version",1,version)&&version==1&&cJSON_IsBool(paused);
        bool value=cJSON_IsTrue(paused);cJSON_Delete(input);
        if(!valid)return httpd_resp_send_err(request,HTTPD_400_BAD_REQUEST,"invalid_request");
        if(controller_transitioning()){
            httpd_resp_set_status(request,"409 Conflict");
            cJSON *reply=cJSON_CreateObject();cJSON_AddBoolToObject(reply,"ok",false);cJSON_AddStringToObject(reply,"error","monitor_transition_in_progress");
            return json_response(request,reply);
        }
        controller_set_ddc_paused(value);
    }
    return json_response(request,controller_ddc_diagnostics());
}

esp_err_t hdmi_cec_probe(httpd_req_t *request) {
    if(!authorized(request))return httpd_resp_send_err(request,HTTPD_401_UNAUTHORIZED,"unauthorized");
    if(request->content_len)return httpd_resp_send_err(request,HTTPD_400_BAD_REQUEST,"body_not_expected");
    bool accepted=cec_probe();
    httpd_resp_set_status(request,accepted?"202 Accepted":"409 Conflict");
    cJSON *reply=cJSON_CreateObject();cJSON_AddBoolToObject(reply,"ok",accepted);cJSON_AddBoolToObject(reply,"queued",accepted);
    return json_response(request,reply);
}

esp_err_t ddc(httpd_req_t *request)
{
    if (!authorized(request)) return httpd_resp_send_err(request, HTTPD_401_UNAUTHORIZED, "unauthorized");
    if (request->content_len <= 0 || request->content_len > 2048) return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "invalid_body_size");
    char body[2049];
    size_t used = 0;
    while (used < request->content_len) {
        int received = httpd_req_recv(request, body + used, request->content_len - used);
        if (received <= 0) return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "incomplete_body");
        used += received;
    }
    body[used] = 0;
    const char *end = nullptr;
    cJSON *input = cJSON_ParseWithLengthOpts(body, used + 1, &end, true);
    if (!cJSON_IsObject(input)) { cJSON_Delete(input); return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "invalid_json"); }
    MonitorCommand command{};
    int version, code = 0, value = 0;
    const char *id = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(input, "requestID"));
    const char *operation = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(input, "operation"));
    const char *serial = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(input, "serial"));
    bool valid = integer(input, "version", 1, version) && version == 1 && uuid(id) && operation;
    if (valid && !strcmp(operation, "list")) command.operation = MonitorCommand::List;
    else if (valid && (!strcmp(operation, "read") || !strcmp(operation, "background_read") || !strcmp(operation, "write") || !strcmp(operation,"diagnostic_vcp_read") || !strcmp(operation,"diagnostic_vcp_request") || !strcmp(operation,"diagnostic_vcp_reply") || !strcmp(operation,"diagnostic_vcp_invalid_request") || !strcmp(operation,"diagnostic_vcp_guarded_read"))) {
        command.operation = !strcmp(operation,"diagnostic_vcp_guarded_read") ? MonitorCommand::DiagnosticVcpGuardedRead : !strcmp(operation,"diagnostic_vcp_invalid_request") ? MonitorCommand::DiagnosticVcpInvalidRequest : !strcmp(operation,"diagnostic_vcp_request") ? MonitorCommand::DiagnosticVcpRequest : !strcmp(operation,"diagnostic_vcp_reply") ? MonitorCommand::DiagnosticVcpReply : !strcmp(operation,"diagnostic_vcp_read") ? MonitorCommand::DiagnosticVcpRead : !strcmp(operation, "background_read") ? MonitorCommand::BackgroundRead : !strcmp(operation, "read") ? MonitorCommand::Read : MonitorCommand::Write;
        valid = serial && strlen(serial) > 0 && strlen(serial) < sizeof command.serial &&
            !strchr(serial, '\n') && integer(input, "register", 255, code);
        if (valid && command.operation == MonitorCommand::Write) valid = integer(input, "value", 65535, value);
        if (valid) { strcpy(command.serial, serial); command.code = code; command.value = value; }
    } else valid = false;
    if (valid) strcpy(command.request_id, id);
    cJSON_Delete(input);
    if (!valid) return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "invalid_request");
    char prefer[32]={};
    bool power=command.operation==MonitorCommand::Write&&command.code==0xd6;
    bool asynchronous=power&&httpd_req_get_hdr_value_str(request,"Prefer",prefer,sizeof prefer)==ESP_OK&&!strcmp(prefer,"respond-async");
    cJSON *reply=asynchronous?controller_begin(command,40000):controller_request(command);
    if(asynchronous&&cJSON_IsTrue(cJSON_GetObjectItem(reply,"queued")))httpd_resp_set_status(request,"202 Accepted");
    return json_response(request,reply);
}

esp_err_t presets(httpd_req_t *request) {
    if(!authorized(request))return httpd_resp_send_err(request,HTTPD_401_UNAUTHORIZED,"unauthorized");
    MonitorCommand command{};command.operation=MonitorCommand::GetPresets;
    if(request->method!=HTTP_GET) {
        if(request->content_len<=0||request->content_len>(request->method==HTTP_PUT?65535u:2048u))return httpd_resp_send_err(request,HTTPD_400_BAD_REQUEST,"invalid_body_size");
        // Account for the receive buffer and JSON parsing before allocating on C3.
        if(request->content_len+1 > heap_caps_get_largest_free_block(MALLOC_CAP_8BIT) ||
           request->content_len+4096 > heap_caps_get_free_size(MALLOC_CAP_8BIT)){
            httpd_resp_set_status(request,"503 Service Unavailable");
            return httpd_resp_send(request,"insufficient_memory",HTTPD_RESP_USE_STRLEN);
        }
        std::string body(request->content_len+1,'\0');size_t used=0;
        while(used<request->content_len) {
            int n=httpd_req_recv(request,body.data()+used,request->content_len-used);
            if(n<=0)return httpd_resp_send_err(request,HTTPD_400_BAD_REQUEST,"incomplete_body");
            used+=n;
        }
        cJSON *input=cJSON_ParseWithLengthOpts(body.data(),body.size(),nullptr,true);
        const char *id=cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(input,"requestID"));
        int version,revision;
        bool valid=integer(input,"version",1,version)&&version==1&&uuid(id);
        if(valid)snprintf(command.request_id,sizeof command.request_id,"%s",id);
        if(request->method==HTTP_PUT) {
            valid=valid&&integer(input,"expectedRevision",2147483646,revision);
            command.operation=MonitorCommand::PutPresets;command.revision=valid?revision:0;command.document=std::move(body);
        } else {
            const char *preset=cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(input,"presetID"));
            const char *serial=cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(input,"serial"));
            cJSON *target=cJSON_GetObjectItemCaseSensitive(input,"target");
            valid=valid&&serial&&strlen(serial)>0&&strlen(serial)<sizeof command.serial;
            if(cJSON_IsObject(target)) {
                int mode,main,sub;
                valid=valid&&integer(target,"layout",255,mode)&&integer(target,"main",255,main)&&integer(target,"secondary",255,sub);
                command.operation=MonitorCommand::ApplyTarget;command.document=std::move(body);
            } else {valid=valid&&uuid(preset);command.operation=MonitorCommand::ApplyPreset;if(valid)command.preset_id=preset;}
            if(valid)snprintf(command.serial,sizeof command.serial,"%s",serial);
        }
        cJSON_Delete(input);
        if(!valid)return httpd_resp_send_err(request,HTTPD_400_BAD_REQUEST,"invalid_request");
    }
    char prefer[32]={};
    bool asynchronous=httpd_req_get_hdr_value_str(request,"Prefer",prefer,sizeof prefer)==ESP_OK&&!strcmp(prefer,"respond-async");
    bool applying=command.operation==MonitorCommand::ApplyPreset||command.operation==MonitorCommand::ApplyTarget;
    cJSON *reply=asynchronous&&applying?controller_begin(command):controller_request(std::move(command),applying?15000:5000);
    if(asynchronous&&applying&&cJSON_IsTrue(cJSON_GetObjectItem(reply,"queued")))httpd_resp_set_status(request,"202 Accepted");
    const char *error=cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(reply,"error"));
    if(error&&!strcmp(error,"revision_conflict"))httpd_resp_set_status(request,"409 Conflict");
    return json_response(request,reply);
}

esp_err_t receipt(httpd_req_t *request){
    if(!authorized(request))return httpd_resp_send_err(request,HTTPD_401_UNAUTHORIZED,"unauthorized");
    char query[96]={},id[40]={};
    if(httpd_req_get_url_query_str(request,query,sizeof query)!=ESP_OK||httpd_query_key_value(query,"id",id,sizeof id)!=ESP_OK||!uuid(id))
        return httpd_resp_send_err(request,HTTPD_400_BAD_REQUEST,"invalid_request_id");
    if(request->method==HTTP_GET)return json_response(request,controller_poll(id));
    cJSON *reply=cJSON_CreateObject();cJSON_AddBoolToObject(reply,"ok",controller_cancel(id));cJSON_AddStringToObject(reply,"requestID",id);return json_response(request,reply);
}
// Legacy synchronous endpoints run outside the server task. Bound resource use;
// quick status, receipt and cancellation endpoints always stay responsive.
using Handler=esp_err_t(*)(httpd_req_t*);
struct AsyncRequest{httpd_req_t *request;Handler handler;};
QueueHandle_t http_queue;
void serve_async(void *){
    AsyncRequest work{};
    for(;;){
        if(xQueueReceive(http_queue,&work,portMAX_DELAY)==pdTRUE){
            work.handler(work.request);
            httpd_req_async_handler_complete(work.request);
        }
    }
}
esp_err_t unavailable(httpd_req_t *request){httpd_resp_set_status(request,"503 Service Unavailable");return httpd_resp_send(request,"busy",HTTPD_RESP_USE_STRLEN);}
esp_err_t dispatch(httpd_req_t *request,Handler handler){
    if(!authorized(request))return httpd_resp_send_err(request,HTTPD_401_UNAUTHORIZED,"unauthorized");
    // Keep small async intent submissions on the server so they can supersede
    // a legacy synchronous request while the worker waits for the monitor.
    char prefer[32]={};
    if(request->method==HTTP_POST && request->content_len<=2048 &&
       httpd_req_get_hdr_value_str(request,"Prefer",prefer,sizeof prefer)==ESP_OK && !strcmp(prefer,"respond-async") &&
       handler==presets)return handler(request);
    if(!uxQueueSpacesAvailable(http_queue))return unavailable(request);
    AsyncRequest work{nullptr,handler};
    if(httpd_req_async_handler_begin(request,&work.request)!=ESP_OK)return unavailable(request);
    if(xQueueSend(http_queue,&work,0)!=pdTRUE){
        unavailable(work.request);httpd_req_async_handler_complete(work.request);
    }
    return ESP_OK;
}
esp_err_t observation(httpd_req_t *request){
    if(!authorized(request))return httpd_resp_send_err(request,HTTPD_401_UNAUTHORIZED,"unauthorized");
    return json_response(request,controller_observation());
}
esp_err_t ddc_dispatch(httpd_req_t *request){return dispatch(request,ddc);}
esp_err_t presets_dispatch(httpd_req_t *request){
    if(request->method==HTTP_GET)return presets(request);
    return dispatch(request,presets);
}

esp_err_t status(httpd_req_t *request) {
    if(!authorized(request))return httpd_resp_send_err(request,HTTPD_401_UNAUTHORIZED,"unauthorized");
    cJSON *reply=cJSON_CreateObject();cJSON_AddBoolToObject(reply,"ok",true);
    cJSON_AddStringToObject(reply,"homeProtocol","homekit");
    cJSON_AddNumberToObject(reply,"homekitInputs",homekit_inputs_count());
    cJSON_AddBoolToObject(reply,"homekitPaired",homekit_is_paired());
    cJSON_AddItemToObject(reply,"indicator",indicator_status());
    cJSON_AddNumberToObject(reply,"internalFree",heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    cJSON_AddNumberToObject(reply,"psramFree",heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    cJSON_AddNumberToObject(reply,"uptime",esp_timer_get_time()/1000000);
    cJSON_AddStringToObject(reply,"firmware",esp_app_get_description()->version);
    char hash[65];for(unsigned i=0;i<32;i++)snprintf(hash+2*i,3,"%02x",esp_app_get_description()->app_elf_sha256[i]);
    cJSON_AddStringToObject(reply,"buildHash",hash);
    cJSON_AddNumberToObject(reply,"resetReason",esp_reset_reason());
    cJSON_AddNumberToObject(reply,"internalMinimum",heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL));
    cJSON_AddNumberToObject(reply,"internalLargestBlock",heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
#if CONFIG_IDF_TARGET_ESP32C3
    cJSON *stacks=cJSON_AddObjectToObject(reply,"stackFreeMinimum");
    for(const char *name:{"main","httpd","http_command","monitor_owner","homekit_state","hdmi_cec","nimble_host"}){
        TaskHandle_t task=xTaskGetHandle(name);
        if(task)cJSON_AddNumberToObject(stacks,name,uxTaskGetStackHighWaterMark(task));
    }
#endif
#if CONFIG_FREERTOS_RUN_TIME_STATS_USING_ESP_TIMER
    if(auto owner=xTaskGetHandle("monitor_owner")){
        TaskStatus_t task{};
        vTaskGetInfo(owner,&task,pdFALSE,eInvalid);
        cJSON_AddNumberToObject(reply,"monitorOwnerCpuUs",task.ulRunTimeCounter);
        cJSON_AddNumberToObject(reply,"sampleTimeUs",esp_timer_get_time());
    }
#endif
    cJSON_AddNumberToObject(reply,"inputEpoch",controller_input_generation());
    cJSON_AddBoolToObject(reply,"transitioning",controller_transitioning());
    cJSON_AddBoolToObject(reply,"ddcPaused",controller_ddc_paused());
    cJSON_AddBoolToObject(reply,"backgroundDDCQuiet",controller_hdmi_quiet());
    return json_response(request,reply);
}

esp_err_t wake_http(httpd_req_t *request) {
    if(!authorized(request))return httpd_resp_send_err(request,HTTPD_401_UNAUTHORIZED,"unauthorized");
    if(request->method==HTTP_GET)return json_response(request,wake_status());
    bool accepted=false;
    if(!strcmp(request->uri,"/api/v1/wake/pairing"))accepted=wake_pairing();
    else {
        char query[128]={},id[12]={},generation[16]={};
        if(httpd_req_get_url_query_str(request,query,sizeof query)==ESP_OK&&httpd_query_key_value(query,"id",id,sizeof id)==ESP_OK&&httpd_query_key_value(query,"generation",generation,sizeof generation)==ESP_OK){
            char *id_end,*generation_end;unsigned long slot=strtoul(id,&id_end,10),number=strtoul(generation,&generation_end,10);
            if(id[0]&&generation[0]&&!*id_end&&!*generation_end&&slot<3&&number<=UINT32_MAX)accepted=wake_request(slot,number);
        }
    }
    if(!accepted)httpd_resp_set_status(request,"409 Conflict");
    cJSON *reply=cJSON_CreateObject();cJSON_AddBoolToObject(reply,"ok",accepted);cJSON_AddBoolToObject(reply,"queued",accepted);
    return json_response(request,reply);
}
esp_err_t pairing(httpd_req_t *request){
    if(!authorized(request))return httpd_resp_send_err(request,HTTPD_401_UNAUTHORIZED,"unauthorized");
    return json_response(request,homekit_pairing());
}
esp_err_t model(httpd_req_t *request){
    if(!authorized(request))return httpd_resp_send_err(request,HTTPD_401_UNAUTHORIZED,"unauthorized");
    return json_response(request,homekit_model());
}

}

void web_start()
{
    if (server) return;
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
#if CONFIG_IDF_TARGET_ESP32C3
    config.stack_size = 6144;
#else
    config.stack_size = 8192;
#endif
    config.max_uri_handlers = 24;
    config.recv_wait_timeout = 3;
    config.send_wait_timeout = 3;
#if CONFIG_IDF_TARGET_ESP32C3
    ESP_LOGI("web", "C3_HTTP_START free=%u minimum=%u largest=%u",
        (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
        (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL),
        (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
#endif
    http_queue=xQueueCreate(2,sizeof(AsyncRequest));
    ESP_ERROR_CHECK(http_queue?ESP_OK:ESP_ERR_NO_MEM);
    ESP_ERROR_CHECK(xTaskCreate(serve_async,"http_command",8192,nullptr,4,nullptr)==pdPASS?ESP_OK:ESP_ERR_NO_MEM);
    ESP_ERROR_CHECK(httpd_start(&server, &config));
    httpd_uri_t route = {};
    route.uri="/api/v1/hdmi/silent";route.method=HTTP_GET;route.handler=silent_hdmi;
    ESP_ERROR_CHECK(httpd_register_uri_handler(server,&route));
    route.method=HTTP_PUT;ESP_ERROR_CHECK(httpd_register_uri_handler(server,&route));
    route.uri="/api/v1/hdmi/cec";route.method=HTTP_GET;route.handler=hdmi_cec;
    ESP_ERROR_CHECK(httpd_register_uri_handler(server,&route));
    route.method=HTTP_PUT;ESP_ERROR_CHECK(httpd_register_uri_handler(server,&route));
    route.uri="/api/v1/hdmi/cec/probe";route.method=HTTP_POST;route.handler=hdmi_cec_probe;
    ESP_ERROR_CHECK(httpd_register_uri_handler(server,&route));
    route.uri="/api/v1/diagnostics/ddc";route.method=HTTP_GET;route.handler=diagnostic_ddc;
    ESP_ERROR_CHECK(httpd_register_uri_handler(server,&route));
    route.method=HTTP_PUT;ESP_ERROR_CHECK(httpd_register_uri_handler(server,&route));
    route.uri = "/api/v1/ddc";
    route.method = HTTP_POST;
    route.handler = ddc_dispatch;
    ESP_ERROR_CHECK(httpd_register_uri_handler(server, &route));
    route.uri = "/api/v1/homekit/pairing";
    route.method=HTTP_GET;
    route.handler = pairing;
    ESP_ERROR_CHECK(httpd_register_uri_handler(server, &route));
    route.uri="/api/v1/homekit/model";route.method=HTTP_GET;route.handler=model;
    ESP_ERROR_CHECK(httpd_register_uri_handler(server,&route));
    route.uri="/api/v1/presets";route.method=HTTP_GET;route.handler=presets_dispatch;
    ESP_ERROR_CHECK(httpd_register_uri_handler(server,&route));
    route.method=HTTP_PUT;ESP_ERROR_CHECK(httpd_register_uri_handler(server,&route));
    route.uri="/api/v1/presets/apply";route.method=HTTP_POST;
    ESP_ERROR_CHECK(httpd_register_uri_handler(server,&route));
    route.uri="/api/v1/requests";route.method=HTTP_GET;route.handler=receipt;
    ESP_ERROR_CHECK(httpd_register_uri_handler(server,&route));
    route.uri="/api/v1/requests/cancel";route.method=HTTP_POST;
    ESP_ERROR_CHECK(httpd_register_uri_handler(server,&route));
    route.uri="/api/v1/observation";route.method=HTTP_GET;route.handler=observation;
    ESP_ERROR_CHECK(httpd_register_uri_handler(server,&route));
    route.uri="/api/v1/status";route.method=HTTP_GET;route.handler=status;
    ESP_ERROR_CHECK(httpd_register_uri_handler(server,&route));
    route.uri="/api/status";route.method=HTTP_GET;route.handler=wake_http;
    ESP_ERROR_CHECK(httpd_register_uri_handler(server,&route));
    route.uri="/api/wake";route.method=HTTP_POST;ESP_ERROR_CHECK(httpd_register_uri_handler(server,&route));
    route.uri="/api/v1/wake/pairing";ESP_ERROR_CHECK(httpd_register_uri_handler(server,&route));
    ESP_LOGI("monitor_http", "Authenticated API ready on port 80");
}
