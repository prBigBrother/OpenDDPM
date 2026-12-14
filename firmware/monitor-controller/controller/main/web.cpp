#include "controller.h"
#include "cec.h"
#include "matter_presets.h"
#include "wake.h"
#include <esp_heap_caps.h>
#include <esp_timer.h>
#include "controller_private.h"
#include <cmath>
#include <cstring>
#include <cstdio>
#include <string>
#include <esp_http_server.h>
#include <esp_log.h>
#include <platform/CHIPDeviceLayer.h>
#include <app/server/Server.h>
#include <app/server/CommissioningWindowManager.h>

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
    else if (valid && (!strcmp(operation, "read") || !strcmp(operation, "write"))) {
        command.operation = !strcmp(operation, "read") ? MonitorCommand::Read : MonitorCommand::Write;
        valid = serial && strlen(serial) > 0 && strlen(serial) < sizeof command.serial &&
            !strchr(serial, '\n') && integer(input, "register", 255, code);
        if (valid && command.operation == MonitorCommand::Write) valid = integer(input, "value", 65535, value);
        if (valid) { strcpy(command.serial, serial); command.code = code; command.value = value; }
    } else valid = false;
    if (valid) strcpy(command.request_id, id);
    cJSON_Delete(input);
    if (!valid) return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "invalid_request");
    return json_response(request, controller_request(command));
}

esp_err_t presets(httpd_req_t *request) {
    if(!authorized(request))return httpd_resp_send_err(request,HTTPD_401_UNAUTHORIZED,"unauthorized");
    MonitorCommand command{};command.operation=MonitorCommand::GetPresets;
    if(request->method!=HTTP_GET) {
        if(request->content_len<=0||request->content_len>65535)return httpd_resp_send_err(request,HTTPD_400_BAD_REQUEST,"invalid_body_size");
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
            command.operation=MonitorCommand::PutPresets;command.revision=valid?revision:0;command.document=body;
        } else {
            const char *preset=cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(input,"presetID"));
            const char *serial=cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(input,"serial"));
            cJSON *target=cJSON_GetObjectItemCaseSensitive(input,"target");
            valid=valid&&serial&&strlen(serial)>0&&strlen(serial)<sizeof command.serial;
            if(cJSON_IsObject(target)) {
                int mode,main,sub;
                valid=valid&&integer(target,"layout",255,mode)&&integer(target,"main",255,main)&&integer(target,"secondary",255,sub);
                command.operation=MonitorCommand::ApplyTarget;command.document=body;
            } else {valid=valid&&uuid(preset);command.operation=MonitorCommand::ApplyPreset;if(valid)command.preset_id=preset;}
            if(valid)snprintf(command.serial,sizeof command.serial,"%s",serial);
        }
        cJSON_Delete(input);
        if(!valid)return httpd_resp_send_err(request,HTTPD_400_BAD_REQUEST,"invalid_request");
    }
    cJSON *reply=controller_request(command,(command.operation==MonitorCommand::ApplyPreset||command.operation==MonitorCommand::ApplyTarget)?15000:5000);
    const char *error=cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(reply,"error"));
    if(error&&!strcmp(error,"revision_conflict"))httpd_resp_set_status(request,"409 Conflict");
    return json_response(request,reply);
}

esp_err_t status(httpd_req_t *request) {
    if(!authorized(request))return httpd_resp_send_err(request,HTTPD_401_UNAUTHORIZED,"unauthorized");
    cJSON *reply=cJSON_CreateObject();cJSON_AddBoolToObject(reply,"ok",true);
    cJSON_AddNumberToObject(reply,"matterPresets",matter_presets_count());
    cJSON_AddNumberToObject(reply,"internalFree",heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    cJSON_AddNumberToObject(reply,"psramFree",heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    cJSON_AddNumberToObject(reply,"uptime",esp_timer_get_time()/1000000);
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
// CHIP owns the commissioning manager. HTTP and BOOT both schedule this on its thread.
void open_pairing(intptr_t)
{
    auto &manager = chip::Server::GetInstance().GetCommissioningWindowManager();
    if (manager.IsCommissioningWindowOpen()) return;
    auto result = manager.OpenBasicCommissioningWindow(chip::System::Clock::Seconds32(900),
                                                        chip::CommissioningWindowAdvertisement::kDnssdOnly);
    if (result != CHIP_NO_ERROR) ESP_LOGW("matter", "Commissioning window could not be opened");
}
esp_err_t pairing(httpd_req_t *request)
{
    if (!authorized(request)) return httpd_resp_send_err(request, HTTPD_401_UNAUTHORIZED, "unauthorized");
    bool queued = matter_open_pairing();
    cJSON *reply = cJSON_CreateObject();
    cJSON_AddBoolToObject(reply, "ok", queued);
    cJSON_AddBoolToObject(reply, "queued", queued);
    cJSON_AddStringToObject(reply, "qrCode", matter_qr_code());
    cJSON_AddStringToObject(reply, "manualCode", matter_manual_code());
    return json_response(request, reply);
}
}

void web_start()
{
    if (server) return;
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.stack_size = 8192;
    config.max_uri_handlers = 18;
    config.recv_wait_timeout = 3;
    config.send_wait_timeout = 3;
    ESP_ERROR_CHECK(httpd_start(&server, &config));
    httpd_uri_t route = {};
    route.uri="/api/v1/hdmi/cec";route.method=HTTP_GET;route.handler=hdmi_cec;
    ESP_ERROR_CHECK(httpd_register_uri_handler(server,&route));
    route.method=HTTP_PUT;ESP_ERROR_CHECK(httpd_register_uri_handler(server,&route));
    route.uri = "/api/v1/ddc";
    route.method = HTTP_POST;
    route.handler = ddc;
    ESP_ERROR_CHECK(httpd_register_uri_handler(server, &route));
    route.uri = "/api/v1/matter/pairing";
    route.handler = pairing;
    ESP_ERROR_CHECK(httpd_register_uri_handler(server, &route));
    route.uri="/api/v1/presets";route.method=HTTP_GET;route.handler=presets;
    ESP_ERROR_CHECK(httpd_register_uri_handler(server,&route));
    route.method=HTTP_PUT;ESP_ERROR_CHECK(httpd_register_uri_handler(server,&route));
    route.uri="/api/v1/presets/apply";route.method=HTTP_POST;
    ESP_ERROR_CHECK(httpd_register_uri_handler(server,&route));
    route.uri="/api/v1/status";route.method=HTTP_GET;route.handler=status;
    ESP_ERROR_CHECK(httpd_register_uri_handler(server,&route));
    route.uri="/api/status";route.method=HTTP_GET;route.handler=wake_http;
    ESP_ERROR_CHECK(httpd_register_uri_handler(server,&route));
    route.uri="/api/wake";route.method=HTTP_POST;ESP_ERROR_CHECK(httpd_register_uri_handler(server,&route));
    route.uri="/api/v1/wake/pairing";ESP_ERROR_CHECK(httpd_register_uri_handler(server,&route));
    ESP_LOGI("monitor_http", "Authenticated API ready on port 80");
}

bool matter_open_pairing(){return chip::DeviceLayer::PlatformMgr().ScheduleWork(open_pairing)==CHIP_NO_ERROR;}
