#include "controller.h"
#include "presets.h"
#include "wake.h"
#include "cec.h"
#include "hdmi_settings.h"
#include <atomic>
#include <cstring>
#include <cstdio>
#include <new>
#include <mutex>
#include <mbedtls/sha256.h>
#include <cmath>
#include <algorithm>
#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>
extern "C" {
#include "shared_bus.h"
#include "ddc.h"
#include "preset_plan.h"
#include "preset_confirmation.h"
#include "cec_wire.h"
}

namespace {
constexpr char TAG[] = "monitor_owner";
QueueHandle_t queue;
using PublishCallback = void (*)(uint8_t, uint16_t);
std::atomic<PublishCallback> publish{nullptr};
std::atomic<bool> transitioning{false};
std::atomic<bool> ddc_paused{false};
std::atomic<uint32_t> input_generation{0};
SemaphoreHandle_t input_mutex,receipt_mutex;
// The three replay windows retain a request ID and a fixed-size fingerprint.
struct CommandKey {
    char request_id[40]{};
    uint8_t fingerprint[32]{};
    bool encode(const MonitorCommand &c, uint8_t (&out)[32]) const {
        struct Fields {
            uint32_t operation, code, value, revision;
            char serial[64]{};
            uint8_t document[32]{}, preset[32]{};
        } fields{};
        fields.operation=c.operation; fields.code=c.code; fields.value=c.value; fields.revision=c.revision;
        snprintf(fields.serial,sizeof fields.serial,"%s",c.serial);
        auto hash=[](const std::string &s,uint8_t *digest){
            return mbedtls_sha256(reinterpret_cast<const uint8_t*>(s.data()),s.size(),digest,0)==0;
        };
        return hash(c.document,fields.document) && hash(c.preset_id,fields.preset) &&
            mbedtls_sha256(reinterpret_cast<const uint8_t*>(&fields),sizeof fields,out,0)==0;
    }
    void remember(const MonitorCommand &c) {
        if(encode(c,fingerprint))snprintf(request_id,sizeof request_id,"%s",c.request_id);
        else request_id[0]=0;
    }
    bool matches(const MonitorCommand &c) const {
        uint8_t actual[32];
        return encode(c,actual) && memcmp(actual,fingerprint,sizeof actual)==0;
    }
};
struct Receipt {bool used=false,pending=false;CommandKey command;cJSON *reply=nullptr;} receipts[24];
unsigned next_receipt=0;
struct Intent {uint32_t epoch=0;CommandKey command;} intents[32];
unsigned next_intent=0;
struct Job {
    MonitorCommand command;
    std::atomic<unsigned> refs{2};
    SemaphoreHandle_t done = xSemaphoreCreateBinary();
    cJSON *reply = nullptr;
    int64_t deadline;
    const char *failure="queue_full";
    ~Job() { if (done) vSemaphoreDelete(done); cJSON_Delete(reply); }
    void release() { if (refs.fetch_sub(1) == 1) delete this; }
};
struct CachedWrite {
    bool saved_document=false;
    bool used = false;
    CommandKey command;
    cJSON *reply = nullptr;
};
bool changes_input(const MonitorCommand &c){
    return c.operation==MonitorCommand::ApplyPreset||c.operation==MonitorCommand::ApplyTarget||
        (c.operation==MonitorCommand::Write&&(c.code==0x60||c.code==0xe8||c.code==0xe9||c.code==0xd6));
}
bool target_state(const cJSON *row,monitor_state &state){
    int values[3];unsigned i=0;
    for(const char *key:{"layout","main","secondary"}){
        const cJSON *value=cJSON_GetObjectItemCaseSensitive(row,key);
        if(!cJSON_IsNumber(value)||!std::isfinite(value->valuedouble)||value->valuedouble<0||value->valuedouble>255||value->valuedouble!=floor(value->valuedouble))return false;
        values[i++]=value->valueint;
    }
    state={(uint16_t)values[0],(uint16_t)values[1],(uint16_t)values[2]};return preset_state_valid(state);
}
const char *validate_intent(const MonitorCommand &c){
    if(!changes_input(c))return nullptr;
    if(!c.request_id[0])return "invalid_request";
    if(c.operation==MonitorCommand::Write&&!openddpm_ddc_write_allowed(c.code,c.value))return "write_not_allowed";
    if(!presets_bound_to(c.serial))return "monitor_identity_mismatch";
    if(c.operation==MonitorCommand::ApplyPreset||c.operation==MonitorCommand::ApplyTarget){
        cJSON *input=c.operation==MonitorCommand::ApplyTarget?cJSON_Parse(c.document.c_str()):nullptr;
        cJSON *row=input?cJSON_GetObjectItemCaseSensitive(input,"target"):presets_find(c.preset_id.c_str());
        monitor_state target;bool valid=target_state(row,target);
        if(input){const char *serial=cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(input,"serial"));valid=valid&&serial&&!strcmp(serial,c.serial);}
        if(input)cJSON_Delete(input);else cJSON_Delete(row);
        if(!valid)return "invalid_preset";
    }
    return nullptr;
}
bool submit(Job *job){
    xSemaphoreTake(input_mutex,portMAX_DELAY);
    if(const char *error=validate_intent(job->command)){job->failure=error;xSemaphoreGive(input_mutex);return false;}
    bool changing=changes_input(job->command);
    uint32_t previous=input_generation.load(),epoch=0;
    if(changing)for(auto &intent:intents)if(intent.epoch&&!strcmp(intent.command.request_id,job->command.request_id)){
        if(!intent.command.matches(job->command)){job->failure="request_id_conflict";xSemaphoreGive(input_mutex);return false;}
        epoch=intent.epoch;break;
    }
    bool fresh=changing&&!epoch;
    if(fresh){epoch=previous+1;if(!epoch)epoch=1;}
    job->command.input_epoch=epoch;
    bool accepted=xQueueSend(queue,&job,0)==pdTRUE;
    if(fresh&&accepted){
        input_generation=epoch;
        auto &intent=intents[next_intent++%32];
        intent.epoch=epoch;intent.command.remember(job->command);
    }
    xSemaphoreGive(input_mutex);return accepted;
}
bool current(const MonitorCommand &c){return !c.input_epoch||c.input_epoch==input_generation.load();}
CachedWrite cache[20];
size_t cache_next;
uint8_t identity_stamp[16] = {};
char identity_serial[64] = {}, identity_model[32] = {};
bool identity_cached;
// Owned by the monitor worker. Never persisted across a restart.
struct ConfirmedState {
    bool valid=false;
    monitor_state state{};
    uint16_t power=0;
    uint32_t epoch=0;
    int64_t at=0;
    char serial[64]={};
} confirmed_state;
std::mutex observation_mutex;
std::atomic<bool> hdmi_quiet{false};
std::atomic<uint32_t> quiet_epoch{0};
void remember_state(const monitor_state &state,uint16_t power,const char *serial,uint32_t epoch){
    std::lock_guard<std::mutex> lock(observation_mutex);
    confirmed_state.valid=true;confirmed_state.state=state;confirmed_state.power=power;
    confirmed_state.epoch=epoch;confirmed_state.at=esp_timer_get_time();
    snprintf(confirmed_state.serial,sizeof confirmed_state.serial,"%s",serial);
    quiet_epoch=epoch;
    hdmi_quiet=power==1&&cec_hdmi_visible(state.layout,state.main,state.secondary);
}
void invalidate_state(){
    std::lock_guard<std::mutex> lock(observation_mutex);
    confirmed_state.valid=false;hdmi_quiet=false;
}

cJSON *base(const MonitorCommand &command, bool ok, const char *error = nullptr)
{
    cJSON *reply = cJSON_CreateObject();
    cJSON_AddNumberToObject(reply, "version", 1);
    cJSON_AddStringToObject(reply, "requestID", command.request_id);
    cJSON_AddBoolToObject(reply, "ok", ok);
    if (error) cJSON_AddStringToObject(reply, "error", error);
    return reply;
}

cJSON *accepted(const MonitorCommand &command){
    cJSON *reply=base(command,true);cJSON_AddBoolToObject(reply,"queued",true);return reply;
}
void complete_receipt(const MonitorCommand &command,cJSON *reply){
    xSemaphoreTake(receipt_mutex,portMAX_DELAY);
    for(auto &entry:receipts)if(entry.used&&!strcmp(entry.command.request_id,command.request_id)){
        cJSON_Delete(entry.reply);entry.reply=cJSON_Duplicate(reply,true);entry.pending=false;break;
    }
    xSemaphoreGive(receipt_mutex);
}

bool within(int64_t deadline){return esp_timer_get_time()<deadline;}
void settle(unsigned ms,int64_t deadline){
    int64_t remaining=deadline-esp_timer_get_time();
    if(remaining>0)vTaskDelay(pdMS_TO_TICKS(std::min<int64_t>(ms,(remaining+999)/1000)));
}
bool identity(char serial[64], char model[32],int64_t deadline)
{
    if (identity_cached) {
        uint8_t header[16] = {};
        for (unsigned attempt = 0; attempt < 3 && within(deadline); ++attempt) {
            probe_bus_result result = probe_read_header(header);
            if (result == BUS_OK && !memcmp(header, identity_stamp, sizeof header)) {
                snprintf(serial, 64, "%s", identity_serial);
                snprintf(model, 32, "%s", identity_model);
                return true;
            }
            if (result == BUS_OK) break; // Different identity: validate a new full block.
            probe_bus_rearm();
            settle(20 + attempt * 25,deadline);
        }
        identity_cached = false;
    }
    uint8_t edid[128] = {};
    probe_bus_result result = BUS_BUSY;
    for (unsigned attempt = 0; attempt < 3 && within(deadline); ++attempt) {
        result = probe_read_edid(edid);
        if (result == BUS_OK) break;
        // Reads only: bounded retries. Rearm resets our local peripheral with
        // outputs disabled; it sends no recovery clocks or STOP onto HDMI.
        probe_bus_rearm();
        settle(20 + attempt * 25,deadline);
    }
    if (result != BUS_OK) return false;
    static constexpr uint8_t header[8] = {0,255,255,255,255,255,255,0};
    uint8_t sum = 0;
    for (uint8_t byte : edid) sum += byte;
    if (memcmp(edid, header, 8) || sum || edid[8] != 0x10 || edid[9] != 0xac) return false;
    serial[0] = model[0] = 0;
    for (int offset = 54; offset <= 108; offset += 18) {
        if (edid[offset] || edid[offset+1] || edid[offset+2]) continue;
        char *output = edid[offset+3] == 0xff ? serial : edid[offset+3] == 0xfc ? model : nullptr;
        if (!output) continue;
        unsigned count = 0;
        for (int i = 5; i < 18; ++i) {
            uint8_t c = edid[offset+i];
            if (!c || c == '\n') break;
            output[count++] = c >= 32 && c <= 126 ? c : '?';
        }
        while (count && output[count-1] == ' ') --count;
        output[count] = 0;
    }
    bool valid = serial[0] && !strcmp(model, "DELL U4025QW");
    bool numeric_serial_present = (edid[12] || edid[13] || edid[14] || edid[15]) &&
        !(edid[12] == 255 && edid[13] == 255 && edid[14] == 255 && edid[15] == 255);
    if (valid && numeric_serial_present) {
        memcpy(identity_stamp, edid, sizeof identity_stamp);
        snprintf(identity_serial, sizeof identity_serial, "%s", serial);
        snprintf(identity_model, sizeof identity_model, "%s", model);
        identity_cached = true;
    }
    return valid;
}

bool mutation(const MonitorCommand &c) { return c.operation == MonitorCommand::Write || c.operation == MonitorCommand::PutPresets || c.operation == MonitorCommand::ApplyPreset || c.operation == MonitorCommand::ApplyTarget; }
probe_bus_result read_register(uint8_t code, uint16_t &value,int64_t deadline,unsigned retry_ms=30) {
    probe_bus_result result=BUS_BUSY;
    for(unsigned i=0;i<3&&within(deadline);i++) {
        result=probe_get_vcp(code,&value);
        if(!within(deadline))return BUS_TIMEOUT;
        if(result==BUS_OK) { if(publish.load())publish.load()(code,value); return result; }
        probe_bus_rearm();settle(retry_ms,deadline);
    }
    return result;
}
bool read_state(monitor_state &state,int64_t deadline,unsigned retry_ms=30) {
    uint16_t main,sub,mode;
    if(read_register(0x60,main,deadline,retry_ms)!=BUS_OK||read_register(0xe8,sub,deadline,retry_ms)!=BUS_OK||read_register(0xe9,mode,deadline,retry_ms)!=BUS_OK)return false;
    state={mode,(uint16_t)(main&255),(uint16_t)(sub&255)};return preset_state_valid(state);
}
bool verify_power(uint16_t expected,uint32_t epoch,int64_t deadline){
    // Dell can briefly echo the requested D6 and report the previous value
    // again while transitioning. A single matching read is not completion.
    settle(350,deadline);
    int64_t first_match=-1;unsigned matches=0;
    while(within(deadline)&&(!epoch||epoch==input_generation.load())){
        uint16_t observed=0;
        bool match=read_register(0xd6,observed,deadline)==BUS_OK&&observed==expected;
        if(!within(deadline)||(epoch&&epoch!=input_generation.load()))return false;
        if(!match){first_match=-1;matches=0;}
        else {
            if(!matches)first_match=esp_timer_get_time();
            if(++matches>=2&&esp_timer_get_time()-first_match>=500000)return true;
        }
        settle(expected==4?500:100,deadline);
    }
    return false;
}
bool wake_target(const monitor_state &target,uint32_t epoch,int64_t deadline){
    char routes[2][18]={};
    const char *sent[2]={};unsigned sent_count=0;bool warning=false;
    uint16_t inputs[2]={target.main,target.layout?target.secondary:target.main};
    for(uint16_t input:inputs){
        const char *key=input==15?"dp":input==17?"hdmi":"thunderbolt";
        auto &address=routes[sent_count];
        presets_wake_route(key,address);
        if(!address[0])continue;
        bool duplicate=false;for(unsigned i=0;i<sent_count;i++)if(!strcasecmp(address,sent[i]))duplicate=true;
        if(!duplicate)sent[sent_count++]=address;
    }
    if(!within(deadline)||(epoch&&epoch!=input_generation.load()))return true;
    if(sent_count&&!wake_targets(sent,sent_count,target.layout==0x24,epoch))warning=true;
    if(!cec_set_power(cec_hdmi_visible(target.layout,target.main,target.secondary),epoch))warning=true;
    return warning;
}
bool wake_stable_inputs(uint32_t epoch,int64_t deadline){
    monitor_state target{},state{};bool have_target=false;preset_confirmation confirmation{};
    while(within(deadline)&&(!epoch||epoch==input_generation.load())){
        bool read=read_state(state,deadline);
        if(!within(deadline))break;
        bool matches=read&&have_target&&preset_state_matches(state,target);
        if(read&&!matches){target=state;have_target=true;}
        if(preset_confirm(&confirmation,matches,esp_timer_get_time()))return wake_target(target,epoch,deadline);
        settle(100,deadline);
    }
    return true;
}
cJSON *apply_preset(const MonitorCommand &command,int64_t deadline) {
    const int64_t started=esp_timer_get_time();int64_t last_write=0;
    cJSON *input=command.operation==MonitorCommand::ApplyTarget?cJSON_Parse(command.document.c_str()):nullptr;
    cJSON *row=input?cJSON_GetObjectItemCaseSensitive(input,"target"):presets_find(command.preset_id.c_str());
    monitor_state target,state;
    bool valid=target_state(row,target);
    const char *serial=cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(input,"serial"));
    bool matches=input ? serial && !strcmp(serial,command.serial) : presets_bound_to(command.serial);
    if(!input)cJSON_Delete(row);
    cJSON_Delete(input);
    if(!valid)return base(command,false,"invalid_preset");
    if(!matches)return base(command,false,"monitor_identity_mismatch");
    if(!current(command))return base(command,false,"superseded");
    if(!within(deadline))return base(command,false,"deadline_exceeded");
    uint16_t power=0;
    probe_bus_result power_result=read_register(0xd6,power,deadline,200);
    if(!within(deadline))return base(command,false,"deadline_exceeded");
    if(!current(command))return base(command,false,"superseded");
    if(power_result!=BUS_OK)return base(command,false,"power_unavailable");
    if(power==4){
        probe_bus_result waking=probe_set_vcp(0xd6,1);if(waking!=BUS_OK)probe_bus_rearm();
        last_write=esp_timer_get_time();
        settle(200,deadline);
        if(read_register(0xd6,power,deadline)!=BUS_OK||power!=1)return base(command,false,"power_not_verified");
    }
    // PS5 may use DDC when an explicit command leaves quiet mode. Retry only
    // the initial read snapshot, before sending any SET, with bounded gaps.
    bool have_state=false;
    const int64_t initial_deadline=std::min(deadline,esp_timer_get_time()+4000000);
    while(within(initial_deadline)&&current(command)){
        if(read_state(state,initial_deadline,200)){have_state=true;break;}
        settle(250,initial_deadline);
    }
    if(!current(command))return base(command,false,"superseded");
    if(!have_state)return base(command,false,"preset_state_unavailable");
    preset_write actions[4];size_t count=preset_plan(state,target,actions);
    if(count>4)return base(command,false,"invalid_preset");
    for(size_t i=0;i<count;i++) {
        if(!current(command))return base(command,false,"superseded");
        if(esp_timer_get_time()>=deadline)return base(command,false,"deadline_exceeded");
        probe_bus_result result=probe_set_vcp(actions[i].code,actions[i].value);
        last_write=esp_timer_get_time();
        // SET is sent once. A lost acknowledgement is resolved only by reading.
        if(result!=BUS_OK)probe_bus_rearm();
        // Input/layout changes temporarily make Dell's DDC responder unavailable.
        settle(1000,deadline);
        // The last write is checked by the final whole-state confirmation,
        // rather than checking its register and immediately reading it again.
        if(i+1==count)break;
        uint16_t observed=0;bool seen=false;unsigned confirmations=0;
        int64_t step_deadline=esp_timer_get_time()+5000000;
        probe_bus_result read_result=BUS_BUSY;
        while(esp_timer_get_time()<step_deadline&&esp_timer_get_time()<deadline) {
            if(!current(command))return base(command,false,"superseded");
            read_result=read_register(actions[i].code,observed,std::min(deadline,step_deadline),200);
            if(!within(deadline)||!within(step_deadline))break;
            bool matches=read_result==BUS_OK&&(actions[i].code==0x60?(observed&255):observed)==actions[i].value;
            confirmations=matches?confirmations+1:0;
            if(confirmations>=2){seen=true;break;}
            settle(120,deadline);
        }
        if(!seen){
            char error[160];snprintf(error,sizeof error,"preset_step_0x%02x_expected_%u_observed_%u_set_%s_read_%s",actions[i].code,actions[i].value,observed,probe_bus_result_name(result),probe_bus_result_name(read_result));
            return base(command,false,error);
        }
    }
    bool verified=false;preset_confirmation confirmation={};
    int64_t final_deadline=esp_timer_get_time()+8000000;
    while(esp_timer_get_time()<deadline&&esp_timer_get_time()<final_deadline){
        if(!current(command))return base(command,false,"superseded");
        bool matches=read_state(state,std::min(deadline,final_deadline),200)&&preset_state_matches(state,target);
        if(!within(deadline)||!within(final_deadline))break;
        if(preset_confirm(&confirmation,matches,esp_timer_get_time())){verified=true;break;}
        if(!matches)settle(100,deadline);
    }
    const int64_t verified_at=esp_timer_get_time();
    if(!current(command))return base(command,false,"superseded");
    if(!within(deadline))return base(command,false,"deadline_exceeded");
    cJSON *reply=base(command,verified,verified?nullptr:"preset_not_verified");
    if(verified){
        remember_state(state,power,command.serial,command.input_epoch);
        cJSON *observed=cJSON_AddObjectToObject(reply,"state");
        cJSON_AddNumberToObject(observed,"layout",state.layout);
        cJSON_AddNumberToObject(observed,"main",state.main);
        cJSON_AddNumberToObject(observed,"secondary",state.secondary);
        cJSON_AddNumberToObject(observed,"power",power);
    }
    bool wake_warning=verified&&wake_target(target,command.input_epoch,deadline);
    cJSON *timing=cJSON_AddObjectToObject(reply,"timing");
    cJSON_AddNumberToObject(timing,"startedUs",started);cJSON_AddNumberToObject(timing,"lastWriteUs",last_write);
    cJSON_AddNumberToObject(timing,"confirmedUs",verified?verified_at:0);
    cJSON_AddNumberToObject(timing,"wakeQueuedUs",verified?esp_timer_get_time():0);
    cJSON_AddNumberToObject(timing,"monitorMs",(verified_at-started)/1000);cJSON_AddNumberToObject(timing,"inputEpoch",command.input_epoch);
    if(wake_warning)cJSON_AddStringToObject(reply,"wakeWarning","A selected wake target was unavailable; monitor preset was applied.");
    cJSON_AddStringToObject(reply,"presetID",command.preset_id.c_str());
    cJSON_AddBoolToObject(reply,"verified",verified);return reply;
}
cJSON *execute_uncached(const MonitorCommand &command, int64_t deadline)
{
    if(changes_input(command)&&!current(command))return base(command,false,"superseded");
    if(command.operation==MonitorCommand::GetPresets)return presets_get();
    if(command.operation==MonitorCommand::BackgroundRead && controller_hdmi_quiet())return base(command,false,"background_quiet");
    if(ddc_paused.load())return base(command,false,"ddc_paused");
    if(command.operation==MonitorCommand::DiagnosticVcpRequest||command.operation==MonitorCommand::DiagnosticVcpReply||command.operation==MonitorCommand::DiagnosticVcpInvalidRequest||command.operation==MonitorCommand::DiagnosticVcpGuardedRead){
#ifdef OPENDDPM_DIAG_VCP_STAGES
        if(!identity_cached||strcmp(command.serial,identity_serial))return base(command,false,"monitor_identity_unavailable");
        if(command.code!=0x60)return base(command,false,"diagnostic_register_not_allowed");
        bool guarded=command.operation==MonitorCommand::DiagnosticVcpGuardedRead;
        bool invalid=command.operation==MonitorCommand::DiagnosticVcpInvalidRequest;
        bool request=!guarded&&command.operation!=MonitorCommand::DiagnosticVcpReply;
        uint16_t value=0;probe_bus_result result=guarded?probe_diagnostic_guarded_read(&value):probe_diagnostic_vcp_stage(request,invalid,&value);
        cJSON *reply=base(command,result==BUS_OK,result==BUS_OK?nullptr:probe_bus_result_name(result));
        cJSON_AddBoolToObject(reply,"diagnostic",true);cJSON_AddBoolToObject(reply,"identityFromCache",true);
        cJSON_AddStringToObject(reply,"stage",guarded?"guarded_get_and_reply":invalid?"invalid_checksum_request":request?"request_only":"reply_only");
        cJSON_AddNumberToObject(reply,"register",0x60);
        if(!request){
            if(!guarded)cJSON_AddBoolToObject(reply,"freshnessVerified",false);
            if(result==BUS_OK)cJSON_AddNumberToObject(reply,"value",value);
        }
        return reply;
#else
        return base(command,false,"diagnostic_not_enabled");
#endif
    }
    if(command.operation==MonitorCommand::DiagnosticVcpRead){
        // Bench isolation: read ONLY address 0x37, without the routine EDID
        // header check at 0x50. Never used by presets, writes or HomeKit.
        if(!identity_cached||strcmp(command.serial,identity_serial))return base(command,false,"monitor_identity_unavailable");
        if(command.code!=0x60&&command.code!=0xe8&&command.code!=0xe9&&command.code!=0xd6)return base(command,false,"diagnostic_register_not_allowed");
        uint16_t value=0;probe_bus_result result=read_register(command.code,value,deadline);
        cJSON *reply=base(command,result==BUS_OK,result==BUS_OK?nullptr:probe_bus_result_name(result));
        cJSON_AddBoolToObject(reply,"diagnostic",true);cJSON_AddBoolToObject(reply,"identityFromCache",true);
        cJSON_AddNumberToObject(reply,"register",command.code);
        if(result==BUS_OK)cJSON_AddNumberToObject(reply,"value",value);
        return reply;
    }
    if(command.operation==MonitorCommand::State&&confirmed_state.valid&&controller_hdmi_quiet()){
        if(command.serial[0]&&strcmp(command.serial,confirmed_state.serial))return base(command,false,"monitor_identity_mismatch");
        cJSON *reply=base(command,true);
        cJSON_AddStringToObject(reply,"serial",confirmed_state.serial);
        cJSON_AddNumberToObject(reply,"layout",confirmed_state.state.layout);
        cJSON_AddNumberToObject(reply,"main",confirmed_state.state.main);
        cJSON_AddNumberToObject(reply,"secondary",confirmed_state.state.secondary);
        cJSON_AddNumberToObject(reply,"power",confirmed_state.power);
        cJSON_AddNumberToObject(reply,"inputEpoch",confirmed_state.epoch);
        cJSON_AddBoolToObject(reply,"cached",true);
        cJSON_AddNumberToObject(reply,"observedAtUs",confirmed_state.at);
        return reply;
    }
    // Every explicit write must be physically verified again; stale HDMI cache
    // must not survive a failed command, even one which never reached SET.
    if(changes_input(command))invalidate_state();
    if(command.operation==MonitorCommand::Write&&!openddpm_ddc_write_allowed(command.code,command.value))return base(command,false,"write_not_allowed");
    char serial[64] = {}, model[32] = {};
    if (!identity(serial, model,deadline)) return base(command, false, "monitor_identity_unavailable");
    if (esp_timer_get_time() >= deadline) return base(command, false, "queue_expired");
    if(command.operation==MonitorCommand::PutPresets) {
        cJSON *input=cJSON_Parse(command.document.c_str());
        const char *requested=cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(input,"serial"));
        bool matches=requested&&!strcmp(requested,serial);cJSON_Delete(input);
        return matches?presets_put(command):base(command,false,"monitor_identity_mismatch");
    }
    cJSON *reply = base(command, true);
    if (command.operation == MonitorCommand::List) {
        cJSON *rows = cJSON_AddArrayToObject(reply, "monitors");
        cJSON *row = cJSON_CreateObject();
        cJSON_AddStringToObject(row, "serial", serial);
        cJSON_AddStringToObject(row, "name", model);
        cJSON_AddStringToObject(row, "model", "U4025QW");
        cJSON_AddItemToArray(rows, row);
        return reply;
    }
    if(command.operation==MonitorCommand::State){
        if(command.serial[0]&&strcmp(command.serial,serial)){cJSON_Delete(reply);return base(command,false,"monitor_identity_mismatch");}
        uint32_t epoch=input_generation.load();monitor_state state;uint16_t power;
        if(!read_state(state,deadline)||read_register(0xd6,power,deadline)!=BUS_OK||epoch!=input_generation.load()){cJSON_Delete(reply);return base(command,false,"monitor_state_unavailable");}
        remember_state(state,power,serial,epoch);
        cJSON_AddBoolToObject(reply,"cached",false);cJSON_AddNumberToObject(reply,"observedAtUs",confirmed_state.at);
        cJSON_AddStringToObject(reply,"serial",serial);cJSON_AddNumberToObject(reply,"layout",state.layout);
        cJSON_AddNumberToObject(reply,"main",state.main);cJSON_AddNumberToObject(reply,"secondary",state.secondary);cJSON_AddNumberToObject(reply,"power",power);cJSON_AddNumberToObject(reply,"inputEpoch",input_generation.load());return reply;
    }
    if (strcmp(command.serial, serial)) { cJSON_Delete(reply);return base(command,false,"monitor_identity_mismatch"); }
    if(command.operation==MonitorCommand::ApplyPreset||command.operation==MonitorCommand::ApplyTarget) {cJSON_Delete(reply);return apply_preset(command,deadline);}
    cJSON_AddStringToObject(reply, "serial", serial);
    cJSON_AddNumberToObject(reply, "register", command.code);
    uint16_t value = command.value;
    if(!within(deadline)||!current(command)){cJSON_Delete(reply);return base(command,false,!within(deadline)?"deadline_exceeded":"superseded");}
    bool reading=command.operation==MonitorCommand::Read || command.operation==MonitorCommand::BackgroundRead;
    probe_bus_result result=reading?read_register(command.code,value,deadline):probe_set_vcp(command.code,value);
    if(command.operation==MonitorCommand::Write&&command.code==0xd6){
        // SET acknowledgement is not power confirmation, including for queued HAP writes.
        bool verified=verify_power(command.value,command.input_epoch,deadline);
        if(!verified||!within(deadline)||!current(command)){cJSON_Delete(reply);return base(command,false,"power_not_verified");}
        cJSON_AddBoolToObject(reply,"verified",true);result=BUS_OK;
        if(command.value==4&&!cec_set_power(false,command.input_epoch))
            cJSON_AddStringToObject(reply,"wakeWarning","Monitor is off, but HDMI standby could not be queued.");
        if(command.value==1&&wake_stable_inputs(command.input_epoch,deadline))
            cJSON_AddStringToObject(reply,"wakeWarning","Power was verified, but stable inputs or a wake target were unavailable.");
    }
    if(result==BUS_OK&&reading)cJSON_AddNumberToObject(reply,"value",value);
    if (result != BUS_OK) {
        cJSON_ReplaceItemInObject(reply, "ok", cJSON_CreateBool(false));
        cJSON_AddStringToObject(reply, "error", probe_bus_result_name(result));probe_bus_rearm();
    }
    ESP_LOGI(TAG, "%s code=0x%02x result=%s", reading ? "read" : "write",command.code, probe_bus_result_name(result));
    return reply;
}
cJSON *execute(const MonitorCommand &command,int64_t deadline) {
    probe_bus_set_deadline(deadline);
    if(!mutation(command))return execute_uncached(command,deadline);
    const bool put=command.operation==MonitorCommand::PutPresets;
    for(const auto &entry:cache){
        if(!entry.used || strcmp(entry.command.request_id,command.request_id))continue;
        if(!entry.command.matches(command))return base(command,false,"request_id_conflict");
        if(!entry.saved_document)return cJSON_Duplicate(entry.reply,true);
        cJSON *saved=presets_get();
        auto revision=cJSON_GetObjectItemCaseSensitive(saved,"revision");
        if(cJSON_IsNumber(revision) && revision->valuedouble==command.revision+1)return saved;
        cJSON_Delete(saved);
        return base(command,false,"revision_conflict");
    }
    cJSON *reply=execute_uncached(command,deadline);
    auto &entry=cache[cache_next++%20];
    cJSON_Delete(entry.reply);
    entry.used=true;
    entry.saved_document=put && cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(reply,"ok"));
    entry.command.remember(command);
    entry.reply=entry.saved_document?nullptr:cJSON_Duplicate(reply,true);
    return reply;
}

void worker(void *)
{
    presets_init();
    probe_bus_init();
    esp_log_level_set("shared_bus", ESP_LOG_WARN);
    for (;;) {
        Job *job = nullptr;
        if (xQueueReceive(queue, &job, portMAX_DELAY) != pdTRUE) continue;
        xSemaphoreTake(input_mutex,portMAX_DELAY);xSemaphoreGive(input_mutex);
        bool changing=job->command.operation==MonitorCommand::ApplyPreset||job->command.operation==MonitorCommand::ApplyTarget||
            (job->command.operation==MonitorCommand::Write&&(job->command.code==0x60||job->command.code==0xe8||job->command.code==0xe9||job->command.code==0xd6));
        transitioning.store(changing);
        job->reply = esp_timer_get_time() >= job->deadline ? base(job->command, false, "queue_expired") : execute(job->command, job->deadline);
        if(job->command.operation==MonitorCommand::ApplyPreset)
            matter_preset_finished(job->command.preset_id.c_str(),cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(job->reply,"ok")));
        complete_receipt(job->command,job->reply);
        transitioning.store(false);
        xSemaphoreGive(job->done);
        job->release();
    }
}
}

void controller_start()
{
    silent_hdmi_start();
    cec_start();
    queue = xQueueCreate(12, sizeof(Job *));
    input_mutex=xSemaphoreCreateMutex();receipt_mutex=xSemaphoreCreateMutex();assert(queue&&input_mutex&&receipt_mutex);
    assert(xTaskCreate(worker, "monitor_owner", 8192, nullptr, 6, nullptr) == pdPASS);
}

void controller_set_publish_callback(void (*callback)(uint8_t, uint16_t)) { publish.store(callback); }

cJSON *controller_request(MonitorCommand command, uint32_t timeout_ms)
{
    if(command.operation==MonitorCommand::GetPresets)return presets_get();
    auto *job = new (std::nothrow) Job;
    if (!job || !job->done) { delete job; return base(command, false, "out_of_memory"); }
    job->command = std::move(command);
    job->deadline = esp_timer_get_time() + timeout_ms * 1000LL;
    if (!submit(job)) {
        const char *error=job->failure;job->release(); job->release();
        return base(command, false, error);
    }
    cJSON *result;
    if (xSemaphoreTake(job->done, pdMS_TO_TICKS(timeout_ms)) == pdTRUE) { result=job->reply; job->reply=nullptr; }
    else result = base(command, false, "deadline_exceeded");
    job->release();
    return result;
}

bool controller_enqueue(const MonitorCommand &command,uint32_t timeout_ms) {
    auto *job=new(std::nothrow)Job;
    if(!job||!job->done){delete job;return false;}
    job->command=command;job->deadline=esp_timer_get_time()+timeout_ms*1000LL;
    if(!submit(job)){job->release();job->release();return false;}
    job->release();return true;
}

bool controller_transitioning(){return transitioning.load();}
uint32_t controller_input_generation(){return input_generation.load();}
void controller_set_ddc_paused(bool paused){ddc_paused=paused;}
bool controller_ddc_paused(){return ddc_paused.load();}
bool controller_hdmi_quiet(){return silent_hdmi_enabled()&&hdmi_quiet.load()&&quiet_epoch.load()==input_generation.load();}
cJSON *controller_observation(){
    std::lock_guard<std::mutex> lock(observation_mutex);
    const auto &s=confirmed_state;
    const bool quiet=controller_hdmi_quiet();
    const int64_t age=std::max<int64_t>(0,esp_timer_get_time()-s.at);
    const bool valid=s.valid && s.epoch==input_generation.load() && !transitioning.load() &&
        !ddc_paused.load() && (quiet || age<12000000);
    cJSON *reply=cJSON_CreateObject();
    cJSON_AddNumberToObject(reply,"version",1);
    cJSON_AddBoolToObject(reply,"available",valid);
    cJSON_AddBoolToObject(reply,"quiet",quiet);
    if(valid){
        cJSON_AddStringToObject(reply,"serial",s.serial);
        cJSON_AddNumberToObject(reply,"inputEpoch",s.epoch);
        cJSON_AddNumberToObject(reply,"ageMs",age/1000);
        cJSON_AddNumberToObject(reply,"layout",s.state.layout);
        cJSON_AddNumberToObject(reply,"main",s.state.main);
        cJSON_AddNumberToObject(reply,"secondary",s.state.secondary);
        cJSON_AddNumberToObject(reply,"power",s.power);
    }
    return reply;
}
cJSON *controller_ddc_diagnostics(){
    probe_bus_diagnostics bus{};probe_bus_get_diagnostics(&bus);
    cJSON *reply=cJSON_CreateObject();cJSON_AddBoolToObject(reply,"ok",true);cJSON_AddBoolToObject(reply,"paused",controller_ddc_paused());
    cJSON_AddBoolToObject(reply,"backgroundQuiet",controller_hdmi_quiet());
    cJSON_AddBoolToObject(reply,"initialized",bus.initialized);
    cJSON_AddNumberToObject(reply,"gpioSDA",bus.sda_gpio);cJSON_AddNumberToObject(reply,"gpioSCL",bus.scl_gpio);
    cJSON_AddNumberToObject(reply,"sclMirrorGPIO",bus.scl_mirror_gpio);
    cJSON_AddBoolToObject(reply,"sclMirrorHigh",bus.scl_mirror_high);
    cJSON_AddBoolToObject(reply,"sclMirrorRouted",bus.scl_mirror_routed);
    cJSON_AddStringToObject(reply,"accessStrategy",bus.shared_guard?"shared_quiet_20ms_dense_5ms":bus.fresh_stop_access?"fresh_stop_window":"legacy_idle");
    cJSON_AddNumberToObject(reply,"freshStopStarts",bus.fresh_stop_starts);
    cJSON_AddNumberToObject(reply,"silentBusStarts",bus.silent_bus_starts);
    cJSON_AddNumberToObject(reply,"expiredAccessWindows",bus.expired_access_windows);
    cJSON_AddNumberToObject(reply,"lastStopToStartUs",bus.last_stop_to_start_us);
    cJSON_AddNumberToObject(reply,"guardedQuietUs",bus.guarded_quiet_us);
    cJSON_AddNumberToObject(reply,"denseQuietGrants",bus.dense_quiet_grants);
    cJSON_AddNumberToObject(reply,"guardedAttempts",bus.guarded_attempts);
    cJSON_AddNumberToObject(reply,"guardedStopsSeen",bus.guarded_stops_seen);
    cJSON_AddNumberToObject(reply,"guardedStopAnchors",bus.guarded_stop_anchors);
    cJSON_AddNumberToObject(reply,"guardedGrants",bus.guarded_grants);
    cJSON_AddNumberToObject(reply,"guardedMaxAgeUs",bus.guarded_max_age_us);

    cJSON_AddBoolToObject(reply,"sdaHigh",bus.sda_high);cJSON_AddBoolToObject(reply,"sclHigh",bus.scl_high);cJSON_AddBoolToObject(reply,"busBusy",bus.busy);
    cJSON_AddNumberToObject(reply,"attempts",bus.attempts);cJSON_AddStringToObject(reply,"lastResult",probe_bus_result_name(bus.last_result));
    cJSON_AddNumberToObject(reply,"invalidVcpReplies",bus.invalid_vcp_replies);
    cJSON *counts=cJSON_AddObjectToObject(reply,"results");
    for(unsigned i=0;i<8;++i)cJSON_AddNumberToObject(counts,probe_bus_result_name((probe_bus_result)i),bus.results[i]);
    cJSON_AddNumberToObject(reply,"failureCount",bus.failure_count);
    cJSON *history=cJSON_AddArrayToObject(reply,"failures");
    for(unsigned i=0;i<std::min<unsigned>(bus.failure_count,PROBE_FAILURE_HISTORY);++i){
        const auto &f=bus.failures[i];cJSON *item=cJSON_CreateObject();
        cJSON_AddNumberToObject(item,"atUs",f.at_us);cJSON_AddNumberToObject(item,"elapsedUs",f.elapsed_us);
        cJSON_AddStringToObject(item,"result",probe_bus_result_name(f.result));
        cJSON_AddBoolToObject(item,"started",f.started);
        cJSON_AddNumberToObject(item,"address",f.address);cJSON_AddNumberToObject(item,"txBytes",f.tx_len);
        cJSON_AddNumberToObject(item,"rxBytes",f.rx_len);cJSON_AddNumberToObject(item,"receivedBytes",f.received);
        cJSON_AddNumberToObject(item,"rawInterrupts",f.raw);cJSON_AddNumberToObject(item,"hardwareStatus",f.status);
        cJSON_AddNumberToObject(item,"commandsDoneMask",f.commands_done);
        cJSON_AddItemToArray(history,item);
    }
    return reply;
}

cJSON *controller_begin(const MonitorCommand &command,uint32_t timeout_ms){
    if(!command.request_id[0])return base(command,false,"invalid_request");
    xSemaphoreTake(receipt_mutex,portMAX_DELAY);
    for(auto &entry:receipts)if(entry.used&&!strcmp(entry.command.request_id,command.request_id)){
        cJSON *reply=!entry.command.matches(command)?base(command,false,"request_id_conflict"):
            entry.pending?accepted(command):cJSON_Duplicate(entry.reply,true);
        xSemaphoreGive(receipt_mutex);return reply;
    }
    Receipt *slot=nullptr;
    for(unsigned i=0;i<24;i++){auto &entry=receipts[(next_receipt+i)%24];if(!entry.pending){slot=&entry;next_receipt=(next_receipt+i+1)%24;break;}}
    if(!slot){xSemaphoreGive(receipt_mutex);return base(command,false,"queue_full");}
    auto *job=new(std::nothrow)Job;
    if(!job||!job->done){delete job;xSemaphoreGive(receipt_mutex);return base(command,false,"out_of_memory");}
    job->command=command;job->deadline=esp_timer_get_time()+timeout_ms*1000LL;
    if(!submit(job)){const char *error=job->failure;job->release();job->release();xSemaphoreGive(receipt_mutex);return base(command,false,error);}
    cJSON_Delete(slot->reply);slot->reply=nullptr;slot->command.remember(command);slot->pending=slot->used=true;
    job->release();xSemaphoreGive(receipt_mutex);return accepted(command);
}
cJSON *controller_poll(const char *id){
    xSemaphoreTake(receipt_mutex,portMAX_DELAY);
    for(auto &entry:receipts)if(entry.used&&!strcmp(entry.command.request_id,id)){
        MonitorCommand command{};snprintf(command.request_id,sizeof command.request_id,"%s",id);
        cJSON *reply=entry.pending?accepted(command):entry.reply?cJSON_Duplicate(entry.reply,true):base(command,false,"out_of_memory");
        xSemaphoreGive(receipt_mutex);return reply;
    }
    xSemaphoreGive(receipt_mutex);MonitorCommand c{};snprintf(c.request_id,sizeof c.request_id,"%s",id);return base(c,false,"request_not_found");
}
bool controller_cancel(const char *id){
    bool found=false;xSemaphoreTake(input_mutex,portMAX_DELAY);
    for(auto &intent:intents)if(intent.epoch&&!strcmp(intent.command.request_id,id)){
        found=true;if(input_generation.load()==intent.epoch){uint32_t next=intent.epoch+1;input_generation=next?next:1;}break;
    }
    xSemaphoreGive(input_mutex);return found;
}
