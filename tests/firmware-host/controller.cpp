#include <cstdio>
#include <cstring>
#include <cassert>
#include <string>
#include "controller.h"
extern "C" {
#include "shared_bus.h"
}
static bool fake_identity=false;
static unsigned identity_reads=0;
static int64_t clock_us=0;static int reads=0,writes=0,wakes=0,scenario=0;static bool accepts=true;static void *queued_job=nullptr;
static int64_t input_ready_at=0;static uint16_t simulated_input=17;static unsigned premature_reads=0;
static unsigned initial_failures=0;
static unsigned diagnostic_requests=0,diagnostic_replies=0,diagnostic_invalid=0,diagnostic_guarded=0;
probe_bus_result probe_diagnostic_vcp_stage(bool request,bool invalid,uint16_t *value){
 if(invalid){assert(request);diagnostic_invalid++;}
 if(request)diagnostic_requests++;else {diagnostic_replies++;*value=17;}return BUS_OK;
}
probe_bus_result probe_diagnostic_guarded_read(uint16_t *value){diagnostic_guarded++;*value=17;return BUS_OK;}
int64_t esp_timer_get_time(){return clock_us;}
void vTaskDelay(int64_t ms){clock_us+=ms*1000;}
int xQueueSend(void*,const void*p,int){if(accepts)memcpy(&queued_job,p,sizeof queued_job);return accepts;}
void probe_bus_init(){}void probe_bus_rearm(){}void probe_bus_set_deadline(int64_t){}
void probe_bus_get_diagnostics(probe_bus_diagnostics *snapshot){*snapshot={};snapshot->scl_mirror_gpio=-1;}
const char *probe_bus_result_name(probe_bus_result){return "mock";}
probe_bus_result probe_read_edid(uint8_t*){identity_reads++;return BUS_BUSY;}
probe_bus_result probe_read_header(uint8_t*p){identity_reads++;if(!fake_identity)return BUS_BUSY;memset(p,0,16);return BUS_OK;}
probe_bus_result probe_set_vcp(uint8_t code,uint16_t value){writes++;if(scenario==8&&code==0x60){simulated_input=value;input_ready_at=clock_us+900000;}return BUS_OK;}
probe_bus_result probe_get_vcp(uint8_t code,uint16_t *v){
 reads++;clock_us+=1000;
 if(code==0x60&&((scenario==9&&initial_failures++<3)||scenario==10))return BUS_ARGUMENT_ERROR;
 if(scenario==8){
  if(clock_us<input_ready_at){premature_reads++;return BUS_TIMEOUT;}
  *v=code==0x60?simulated_input:code==0xe8?25:code==0xe9?0:1;return BUS_OK;
 }
 if(scenario==1&&code==0xd6){clock_us+=600000;*v=4;return BUS_OK;}
 if(scenario==2&&reads==8)clock_us+=300000;
 if(scenario==3&&code==0xd6){*v=reads==1?4:1;return BUS_OK;}
 if(scenario==5&&code==0xd6){*v=clock_us<27000000?1:4;return BUS_OK;}
 if(scenario==4&&code==0xd6){*v=clock_us<900000?1:4;return BUS_OK;}
 if(scenario==6&&code==0xd6){*v=4;return BUS_OK;}
 if(scenario==7&&code==0x60){*v=17;return BUS_OK;}
 *v=code==0x60?15:code==0xe8?25:code==0xe9?0:1;return BUS_OK;
}
void presets_init(){}
bool presets_bound_to(const char *serial){return !strcmp(serial,"TEST");}
void presets_wake_route(const char *key,char (&address)[18]){
    snprintf(address,sizeof address,"%s",!strcmp(key,"dp")?"AA:BB:CC:DD:EE:FF":"");
}
static bool test_silent_hdmi=true;
void silent_hdmi_start(){}
bool silent_hdmi_enabled(){return test_silent_hdmi;}
void cec_start(){}
static unsigned cec_wakes=0,cec_sleeps=0;
bool cec_set_power(bool on,uint32_t){if(on)cec_wakes++;else cec_sleeps++;return true;}
bool wake_targets(const char*const*,unsigned,bool,uint32_t){wakes++;return true;}
cJSON *presets_get(){return cJSON_Parse(R"({"ok":true,"serial":"TEST","wakeInputs":{"dp":"AA:BB:CC:DD:EE:FF"}})");}
cJSON *presets_find(const char*){return nullptr;}
cJSON *presets_put(const MonitorCommand&){return nullptr;}
void matter_preset_finished(const char*,bool){}
#include "../../firmware/monitor-controller/controller/main/controller.cpp"
MonitorCommand target(const char*id){MonitorCommand c{};c.operation=MonitorCommand::ApplyTarget;strcpy(c.request_id,id);strcpy(c.serial,"TEST");c.document=R"({"serial":"TEST","target":{"layout":0,"main":15,"secondary":25}})";return c;}
int main(){
 assert(!wake_target({0,15,17},0,1000000)&&cec_wakes==0);
 assert(!wake_target({0,17,15},0,1000000)&&cec_wakes==1);
 assert(!wake_target({42,15,17},0,1000000)&&cec_wakes==2);
 wakes=0;

 Job a;a.command=target("A");assert(submit(&a));assert(current(a.command));
 Job invalid;invalid.command=target("bad");invalid.command.operation=MonitorCommand::Write;invalid.command.code=0xd6;invalid.command.value=5;
 assert(!submit(&invalid)&&current(a.command));assert(!strcmp(invalid.failure,"write_not_allowed"));
 invalid.command=target("wrong-monitor");strcpy(invalid.command.serial,"OTHER");assert(!submit(&invalid)&&current(a.command));
 Job b;b.command=target("B");assert(submit(&b)&&!current(a.command));
 Job retry;retry.command=target("A");assert(submit(&retry)&&current(b.command));
 retry.command.document+=" ";assert(!submit(&retry)&&current(b.command));assert(!strcmp(retry.failure,"request_id_conflict"));
 accepts=false;Job full;full.command=target("full");assert(!submit(&full)&&current(b.command));accepts=true;
 auto c=target("deadline");scenario=1;auto *r=apply_preset(c,500000);assert(!cJSON_IsTrue(cJSON_GetObjectItem(r,"ok"))&&writes==0&&wakes==0);cJSON_Delete(r);
 clock_us=0;reads=0;scenario=2;r=apply_preset(c,250000);assert(!cJSON_IsTrue(cJSON_GetObjectItem(r,"verified"))&&wakes==0);cJSON_Delete(r);
 clock_us=0;reads=0;scenario=0;r=apply_preset(c,1000000);assert(cJSON_IsTrue(cJSON_GetObjectItem(r,"verified"))&&wakes==1&&writes==0);assert(cJSON_GetObjectItem(cJSON_GetObjectItem(r,"state"),"main")->valueint==15);cJSON_Delete(r);
 clock_us=0;reads=0;wakes=0;assert(!wake_stable_inputs(0,1000000)&&wakes==1&&clock_us>=200000);
 clock_us=0;reads=0;wakes=0;assert(wake_stable_inputs(0,100000)&&wakes==0);
 clock_us=0;reads=0;scenario=3;assert(!verify_power(4,0,2000000)); // Transient echo is not OFF.
 clock_us=0;reads=0;scenario=4;assert(verify_power(4,0,2500000)&&clock_us>=1400000);
 clock_us=0;reads=0;scenario=0;assert(!verify_power(1,0,600000)); // Too little stable time.
 clock_us=0;reads=0;assert(verify_power(1,0,2000000)&&clock_us>=850000);
 clock_us=0;reads=0;assert(!verify_power(1,input_generation.load()+1,2000000)&&reads==0);
 clock_us=0;reads=0;scenario=5;assert(verify_power(4,0,40000000)&&clock_us>=27500000);
 scenario=0;
 auto receipt_command=target("receipt");auto *receipt_reply=controller_begin(receipt_command);
 assert(cJSON_IsTrue(cJSON_GetObjectItem(receipt_reply,"queued")));cJSON_Delete(receipt_reply);
 auto *job=static_cast<Job*>(queued_job);auto accepted_epoch=input_generation.load();
 receipt_reply=controller_begin(receipt_command);assert(input_generation==accepted_epoch);cJSON_Delete(receipt_reply);
 assert(controller_cancel("receipt"));assert(!current(job->command));auto after_cancel=input_generation.load();
 assert(controller_cancel("receipt")&&input_generation==after_cancel);
 receipt_reply=execute(job->command,job->deadline);assert(!strcmp(cJSON_GetStringValue(cJSON_GetObjectItem(receipt_reply,"error")),"superseded"));
 complete_receipt(job->command,receipt_reply);cJSON_Delete(receipt_reply);job->release();
 receipt_reply=controller_poll("receipt");assert(!cJSON_IsTrue(cJSON_GetObjectItem(receipt_reply,"ok")));cJSON_Delete(receipt_reply);
 assert(!controller_cancel("missing")&&input_generation==after_cancel);
 // All four production paths use the verified monitor state, not the Mac.
 clock_us=0;reads=0;scenario=7;cec_wakes=cec_sleeps=0;
 auto hdmi=target("hdmi");hdmi.document=R"({"serial":"TEST","target":{"layout":0,"main":17,"secondary":25}})";
 r=apply_preset(hdmi,2000000);assert(cJSON_IsTrue(cJSON_GetObjectItem(r,"verified"))&&cec_wakes==1&&cec_sleeps==0);cJSON_Delete(r);
 clock_us=0;reads=0;scenario=0;r=apply_preset(target("no-hdmi"),2000000);
 assert(cJSON_IsTrue(cJSON_GetObjectItem(r,"verified"))&&cec_sleeps==1);cJSON_Delete(r);
 fake_identity=true;identity_cached=true;strcpy(identity_serial,"TEST");strcpy(identity_model,"DELL U4025QW");
 auto power=target("power");power.operation=MonitorCommand::Write;power.code=0xd6;power.value=4;
 clock_us=0;reads=0;scenario=6;r=execute_uncached(power,3000000);
 assert(cJSON_IsTrue(cJSON_GetObjectItem(r,"verified"))&&cec_sleeps==2);cJSON_Delete(r);
 clock_us=0;reads=0;scenario=7;power.value=1;r=execute_uncached(power,3000000);
 assert(cJSON_IsTrue(cJSON_GetObjectItem(r,"verified"))&&cec_wakes==2);cJSON_Delete(r);
 clock_us=0;reads=0;scenario=0;power.value=4;r=execute_uncached(power,1500000);
 assert(!cJSON_IsTrue(cJSON_GetObjectItem(r,"ok"))&&cec_sleeps==2);cJSON_Delete(r);
 clock_us=0;reads=0;scenario=0;power.value=1;r=execute_uncached(power,3000000);
 assert(cJSON_IsTrue(cJSON_GetObjectItem(r,"verified"))&&cec_wakes==2&&cec_sleeps==3);cJSON_Delete(r);
 controller_set_ddc_paused(true);assert(controller_ddc_paused());
 unsigned prior_identity=identity_reads;int prior_reads=reads,prior_writes=writes;
 for(auto operation:{MonitorCommand::List,MonitorCommand::State,MonitorCommand::Read,MonitorCommand::Write,MonitorCommand::ApplyTarget,MonitorCommand::DiagnosticVcpRead,MonitorCommand::DiagnosticVcpRequest,MonitorCommand::DiagnosticVcpReply,MonitorCommand::DiagnosticVcpInvalidRequest,MonitorCommand::DiagnosticVcpGuardedRead}){
  auto paused=target("paused");paused.operation=operation;paused.code=0xd6;paused.value=1;
  r=execute_uncached(paused,clock_us+3000000);
  assert(!strcmp(cJSON_GetStringValue(cJSON_GetObjectItem(r,"error")),"ddc_paused"));cJSON_Delete(r);
 }
 assert(identity_reads==prior_identity&&reads==prior_reads&&writes==prior_writes);
 MonitorCommand saved{};saved.operation=MonitorCommand::GetPresets;r=execute_uncached(saved,clock_us+3000000);
 assert(cJSON_IsTrue(cJSON_GetObjectItem(r,"ok")));cJSON_Delete(r);
 controller_set_ddc_paused(false);assert(!controller_ddc_paused());
 // HDMI telemetry is cached without EDID/VCP traffic, but explicit requests
 // still reach hardware and failed changes cannot retain the old cache.
 scenario=7;clock_us=1000000;identity_cached=true;fake_identity=true;
 remember_state({0,17,25},1,"TEST",input_generation.load());
 MonitorCommand state{};state.operation=MonitorCommand::State;
 unsigned identity_before=identity_reads;int reads_before=reads;
 clock_us+=60000000;r=execute_uncached(state,clock_us+3000000);
 assert(cJSON_IsTrue(cJSON_GetObjectItem(r,"cached"))&&identity_reads==identity_before&&reads==reads_before);cJSON_Delete(r);
 r=controller_observation();assert(cJSON_IsTrue(cJSON_GetObjectItem(r,"available"))&&cJSON_GetObjectItem(r,"ageMs")->valuedouble>=60000);cJSON_Delete(r);
 auto background=target("background");background.operation=MonitorCommand::BackgroundRead;background.code=0x10;
 r=execute_uncached(background,clock_us+3000000);
 assert(!strcmp(cJSON_GetStringValue(cJSON_GetObjectItem(r,"error")),"background_quiet")&&identity_before==identity_reads&&reads_before==reads);cJSON_Delete(r);
 test_silent_hdmi=false;assert(!controller_hdmi_quiet());
 r=controller_observation();assert(!cJSON_IsTrue(cJSON_GetObjectItem(r,"available")));cJSON_Delete(r);
 r=execute_uncached(state,clock_us+3000000);
 assert(cJSON_IsTrue(cJSON_GetObjectItem(r,"ok"))&&!cJSON_IsTrue(cJSON_GetObjectItem(r,"cached"))&&reads>reads_before);cJSON_Delete(r);
 test_silent_hdmi=true;assert(controller_hdmi_quiet());
 auto explicit_read=target("read");explicit_read.operation=MonitorCommand::Read;explicit_read.code=0xd6;
 r=execute_uncached(explicit_read,clock_us+3000000);assert(cJSON_IsTrue(cJSON_GetObjectItem(r,"ok"))&&reads>reads_before);cJSON_Delete(r);
 controller_set_ddc_paused(true);r=execute_uncached(state,clock_us+3000000);
 assert(!cJSON_IsTrue(cJSON_GetObjectItem(r,"ok")));cJSON_Delete(r);controller_set_ddc_paused(false);
 input_generation++;assert(!controller_hdmi_quiet());
 reads_before=reads;r=execute_uncached(state,clock_us+3000000);
 assert(cJSON_IsTrue(cJSON_GetObjectItem(r,"ok"))&&!cJSON_IsTrue(cJSON_GetObjectItem(r,"cached"))&&reads>reads_before&&controller_hdmi_quiet());cJSON_Delete(r);
 identity_cached=false;fake_identity=false;
 auto failed_change=target("failed-change");failed_change.operation=MonitorCommand::Write;failed_change.code=0xd6;failed_change.value=4;
 r=execute_uncached(failed_change,clock_us+3000000);
 assert(!cJSON_IsTrue(cJSON_GetObjectItem(r,"ok"))&&!confirmed_state.valid&&!controller_hdmi_quiet());cJSON_Delete(r);
 remember_state({36,25,15},1,"TEST",input_generation.load());assert(!controller_hdmi_quiet());
 scenario=8;clock_us=0;writes=0;premature_reads=0;input_ready_at=0;simulated_input=17;
 r=apply_preset(target("settle"),5000000);
 assert(cJSON_IsTrue(cJSON_GetObjectItem(r,"verified"))&&writes==1&&premature_reads==0);cJSON_Delete(r);
 puts("PASS: input SET is sent once and delayed monitor readiness is respected before verification");
 scenario=9;clock_us=0;writes=0;initial_failures=0;
 r=apply_preset(target("initial-retry"),8000000);
 assert(cJSON_IsTrue(cJSON_GetObjectItem(r,"verified"))&&initial_failures>3&&writes==0);cJSON_Delete(r);
 scenario=10;clock_us=0;writes=0;
 r=apply_preset(target("initial-never-ready"),8000000);
 assert(!cJSON_IsTrue(cJSON_GetObjectItem(r,"verified"))&&writes==0&&clock_us<=4010000);cJSON_Delete(r);
 puts("PASS: initial state retries recover transient replies, remain bounded, and send no SET on failure");
 scenario=0;identity_cached=true;strcpy(identity_serial,"TEST");
 auto diagnostic=target("diagnostic");diagnostic.operation=MonitorCommand::DiagnosticVcpRead;diagnostic.code=0x60;
 prior_identity=identity_reads;prior_reads=reads;prior_writes=writes;
 r=execute_uncached(diagnostic,clock_us+3000000);
 assert(cJSON_IsTrue(cJSON_GetObjectItem(r,"ok"))&&cJSON_IsTrue(cJSON_GetObjectItem(r,"identityFromCache")));
 assert(identity_reads==prior_identity&&reads==prior_reads+1&&writes==prior_writes);cJSON_Delete(r);
 diagnostic.code=0xff;r=execute_uncached(diagnostic,clock_us+3000000);
 assert(!cJSON_IsTrue(cJSON_GetObjectItem(r,"ok"))&&reads==prior_reads+1);cJSON_Delete(r);
 diagnostic.code=0x60;strcpy(diagnostic.serial,"OTHER");r=execute_uncached(diagnostic,clock_us+3000000);
 assert(!cJSON_IsTrue(cJSON_GetObjectItem(r,"ok"))&&reads==prior_reads+1);cJSON_Delete(r);
 strcpy(diagnostic.serial,"TEST");identity_cached=false;r=execute_uncached(diagnostic,clock_us+3000000);
 assert(!cJSON_IsTrue(cJSON_GetObjectItem(r,"ok"))&&reads==prior_reads+1&&identity_reads==prior_identity&&writes==prior_writes);cJSON_Delete(r);
 puts("PASS: diagnostic VCP-only read requires a previously validated identity, skips EDID, rejects unrelated registers and never writes");
 identity_cached=true;strcpy(diagnostic.serial,"TEST");diagnostic.code=0x60;
 prior_reads=reads;prior_writes=writes;prior_identity=identity_reads;
 for(auto operation:{MonitorCommand::DiagnosticVcpRequest,MonitorCommand::DiagnosticVcpReply,MonitorCommand::DiagnosticVcpInvalidRequest,MonitorCommand::DiagnosticVcpGuardedRead}){
  diagnostic.operation=operation;r=execute_uncached(diagnostic,clock_us+3000000);
#ifdef OPENDDPM_DIAG_VCP_STAGES
  assert(cJSON_IsTrue(cJSON_GetObjectItem(r,"ok")));
  if(operation==MonitorCommand::DiagnosticVcpReply)assert(cJSON_IsFalse(cJSON_GetObjectItem(r,"freshnessVerified")));
#else
  assert(!cJSON_IsTrue(cJSON_GetObjectItem(r,"ok")));
#endif
  cJSON_Delete(r);
 }
#ifdef OPENDDPM_DIAG_VCP_STAGES
 assert(diagnostic_requests==2&&diagnostic_replies==1&&diagnostic_invalid==1&&diagnostic_guarded==1);
#else
 assert(diagnostic_requests==0&&diagnostic_replies==0&&diagnostic_invalid==0&&diagnostic_guarded==0);
#endif
 unsigned stages=diagnostic_requests+diagnostic_replies+diagnostic_guarded;
 diagnostic.code=0xd6;r=execute_uncached(diagnostic,clock_us+3000000);assert(!cJSON_IsTrue(cJSON_GetObjectItem(r,"ok")));cJSON_Delete(r);
 diagnostic.code=0x60;identity_cached=false;r=execute_uncached(diagnostic,clock_us+3000000);assert(!cJSON_IsTrue(cJSON_GetObjectItem(r,"ok")));cJSON_Delete(r);
 assert(diagnostic_requests+diagnostic_replies+diagnostic_guarded==stages&&reads==prior_reads&&writes==prior_writes&&identity_reads==prior_identity);
 puts("PASS: bench stages are opt-in, single-operation, identity/register restricted and do not claim response freshness");
 puts("PASS: HDMI telemetry avoids bus IO; explicit reads, epochs, pause and failed mutations retain verification semantics");
 puts("PASS: diagnostic DDC pause rejects identity/VCP/preset IO while retaining stored-preset access");
 puts("PASS: HDMI preset / monitor ON wake; non-HDMI preset / monitor OFF standby; no CEC on failed power verification");
 puts("PASS: asynchronous receipts reuse UUIDs, expose completion, and cancel only the matching intent");
 puts("PASS: power verification rejects transient D6 echoes, waits for stable power, and respects deadline/supersession");
 puts("PASS: actual owner rejects invalid/conflicting intents without cancellation, preserves UUID retries and queue rollback, and forbids late power SET / Wake");
}
