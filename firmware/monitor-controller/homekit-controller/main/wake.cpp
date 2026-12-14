#include "wake.h"
#include "indicator.h"
#include "controller.h"
#include <esp_timer.h>
#include <esp_random.h>
#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <atomic>
#include <cstring>
#include <cstdio>
extern "C" {
#include "host/ble_hs.h"
#include "host/ble_gap.h"
#include "host/ble_gatt.h"
#include "host/ble_sm.h"
#include "host/ble_store.h"
#include "nimble/nimble_port.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"
#include "store/config/ble_store_config.h"
#include "nimble/nimble_port_freertos.h"
void ble_store_config_init(void);
}
namespace {
constexpr unsigned MAX_PEERS=3;
const uint8_t report_map[]={0x05,0x01,0x09,0x06,0xa1,0x01,0x85,0x01,0x05,0x07,0x19,0xe0,0x29,0xe7,0x15,0x00,0x25,0x01,0x75,0x01,0x95,0x08,0x81,0x02,0x95,0x01,0x75,0x08,0x81,0x01,0x95,0x06,0x75,0x08,0x15,0x00,0x25,0x65,0x05,0x07,0x19,0x00,0x29,0x65,0x81,0x00,0xc0};
ble_uuid16_t hid_uuid=BLE_UUID16_INIT(0x1812),info_uuid=BLE_UUID16_INIT(0x2a4a),map_uuid=BLE_UUID16_INIT(0x2a4b),control_uuid=BLE_UUID16_INIT(0x2a4c),report_uuid=BLE_UUID16_INIT(0x2a4d),reference_uuid=BLE_UUID16_INIT(0x2908);
ble_gatt_chr_def characteristics[5]={};ble_gatt_dsc_def descriptors[2]={};
ble_npl_callout pump_timer;
uint16_t input_handle;
struct Pending {uint16_t connection=0xffff;bool notify=false;} subscriptions[MAX_PEERS];
struct Peer { bool used=false,encrypted=false,bonded=false,subscribed=false,known=false,allowed=false,security_requested=false;uint16_t connection=0;uint32_t generation=0;int64_t connected_at=0;ble_addr_t identity={};char address[18]={}; char name[97]={};unsigned name_attempts=0;int64_t name_next=0; };
struct WakeResult {char address[18]={};unsigned presses=0,releases=0,errors=0;int64_t first_press=0,last_release=0;};
struct Snapshot { WakeResult wake[2];unsigned wake_count=0;bool wake_parallel=false,wake_cancelled=false;uint32_t wake_epoch=0; Peer peers[MAX_PEERS];ble_addr_t bonds[4];int bond_count=0;bool ready=false,busy=false,advertising=false;unsigned presses=0,releases=0,errors=0,reconnect_attempts=0;int reconnect_error=0,last_disconnect=0,last_connect_status=0;unsigned connect_failures=0,directed_attempts=0;bool directed=false;char reconnect_target[18]={}; } state,snapshot;
portMUX_TYPE snapshot_lock=portMUX_INITIALIZER_UNLOCKED;
std::atomic<int64_t> pairing_until{0};
bool initialized=false;
int64_t next_advertise=0,next_reconnect=0;
bool advertised_pairing=false;
unsigned advertising_round=0;
struct Target {unsigned slot=0,generation=0;};
struct Command {Target targets[2];unsigned count=0;bool parallel=false;uint32_t epoch=0;};QueueHandle_t commands;
struct Sequence {bool active=false,parallel=false,down[2]={},valid[2]={};unsigned count=0,index=0,phase=0;Target targets[2];uint32_t epoch=0;int64_t next=0;} sequence;
bool pairing_open(){return esp_timer_get_time()<pairing_until.load();}
void publish(){portENTER_CRITICAL(&snapshot_lock);snapshot=state;portEXIT_CRITICAL(&snapshot_lock);}
Snapshot copy(){portENTER_CRITICAL(&snapshot_lock);auto result=snapshot;portEXIT_CRITICAL(&snapshot_lock);return result;}
void address(const ble_addr_t &a,char output[18]){snprintf(output,18,"%02X:%02X:%02X:%02X:%02X:%02X",a.val[5],a.val[4],a.val[3],a.val[2],a.val[1],a.val[0]);}
Peer *peer(uint16_t connection){for(auto &p:state.peers)if(p.used&&p.connection==connection)return &p;return nullptr;}
void refresh(Peer &p){
    ble_gap_conn_desc d;
    if(ble_gap_conn_find(p.connection,&d))return;
    p.encrypted=d.sec_state.encrypted;p.bonded=d.sec_state.bonded;p.identity=d.peer_id_addr;address(d.peer_id_addr,p.address);
}
void bonds(){state.bond_count=0;ble_store_util_bonded_peers(state.bonds,&state.bond_count,4);}
bool ready(const Peer &p){return p.used&&p.encrypted&&p.bonded&&p.subscribed&&input_handle;}
int send(Peer &p,bool down){
    uint8_t report[8]={};if(down)report[0]=2; // Left Shift, followed by an explicit key release.
    os_mbuf *buffer=ble_hs_mbuf_from_flat(report,sizeof report);if(!buffer)return BLE_HS_ENOMEM;
    return ble_gatts_notify_custom(p.connection,input_handle,buffer);
}
int access(uint16_t connection,uint16_t,ble_gatt_access_ctxt *context,void *arg){
    uintptr_t kind=(uintptr_t)arg;
    if(kind==0){const uint8_t info[]={0x11,0x01,0,3};return os_mbuf_append(context->om,info,sizeof info)?BLE_ATT_ERR_INSUFFICIENT_RES:0;}
    if(kind==1)return os_mbuf_append(context->om,report_map,sizeof report_map)?BLE_ATT_ERR_INSUFFICIENT_RES:0;
    if(kind==2)return OS_MBUF_PKTLEN(context->om)==1?0:BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
    if(kind==4){const uint8_t reference[]={1,1};return os_mbuf_append(context->om,reference,2)?BLE_ATT_ERR_INSUFFICIENT_RES:0;}
    Peer *p=peer(connection);
    if(!p)return BLE_ATT_ERR_INSUFFICIENT_AUTHEN;
    refresh(*p);
    if(!p->encrypted||!p->bonded){
        return BLE_ATT_ERR_INSUFFICIENT_AUTHEN;
    }
    uint8_t report[8]={};return os_mbuf_append(context->om,report,sizeof report)?BLE_ATT_ERR_INSUFFICIENT_RES:0;
}
static void clean_name(const char *input, size_t length, char out[97]) {
    size_t pos = 0, used = 0;
    while (pos < length && used < 97 - 1) {
        unsigned char c = (unsigned char)input[pos];
        size_t n = c < 0x80 ? 1 : c >= 0xc2 && c <= 0xdf ? 2 :
                   c >= 0xe0 && c <= 0xef ? 3 : c >= 0xf0 && c <= 0xf4 ? 4 : 0;
        if (!c) break;
        if (!n) { pos++; continue; }
        if (pos + n > length || used + n > 97 - 1) break;
        bool valid = true;
        for (size_t j = 1; j < n; j++)
            if (((unsigned char)input[pos+j] & 0xc0) != 0x80) valid = false;
        unsigned char second = n > 1 ? (unsigned char)input[pos+1] : 0;
        if ((c == 0xe0 && second < 0xa0) || (c == 0xed && second >= 0xa0) ||
            (c == 0xf0 && second < 0x90) || (c == 0xf4 && second >= 0x90)) valid = false;
        if (!valid) { pos++; continue; }
        if (c >= 0x20 && c != 0x7f) { memcpy(out + used, input + pos, n); used += n; }
        pos += n;
    }
    while (used && out[used-1] == ' ') used--;
    out[used] = 0;
}
int peer_name(uint16_t connection,const ble_gatt_error *error,ble_gatt_attr *attribute,void *argument){
    auto *p=peer(connection);
    if(!p||p->generation!=(uint32_t)(uintptr_t)argument||error->status||!attribute)return 0;
    char data[97]={};unsigned size=OS_MBUF_PKTLEN(attribute->om);if(size>96)size=96;
    if(!os_mbuf_copydata(attribute->om,0,size,data)){clean_name(data,size,p->name);publish();}
    return 0;
}
int gap(ble_gap_event *event,void *){
    if(event->type==BLE_GAP_EVENT_CONNECT){
        state.last_connect_status=event->connect.status;
        if(event->connect.status){state.connect_failures++;state.advertising=false;next_advertise=esp_timer_get_time()+200000;}
    }
    if(event->type==BLE_GAP_EVENT_ADV_COMPLETE){state.advertising=false;next_advertise=esp_timer_get_time()+100000;}
    if(event->type==BLE_GAP_EVENT_CONNECT&&!event->connect.status){
        for(auto &p:state.peers)if(!p.used){
            p=Peer{};p.used=true;p.connection=event->connect.conn_handle;p.generation=esp_random();p.allowed=pairing_open();p.connected_at=esp_timer_get_time();refresh(p);
            for(auto &pending:subscriptions)if(pending.connection==p.connection){p.subscribed=pending.notify;pending=Pending{};}
            bonds();
            for(int i=0;i<state.bond_count;i++)if(p.identity.type==state.bonds[i].type&&!memcmp(p.identity.val,state.bonds[i].val,6))p.known=true;
            if(!p.known&&!p.allowed)ble_gap_terminate(p.connection,BLE_ERR_REM_USER_CONN_TERM);
            ESP_LOGI("monitor_wake","BLE_CONNECTED conn=%u known=%d pairing_allowed=%d",p.connection,p.known,p.allowed);
            break;
        }
    }else if(event->type==BLE_GAP_EVENT_DISCONNECT){state.last_disconnect=event->disconnect.reason;next_reconnect=0;auto *p=peer(event->disconnect.conn.conn_handle);if(p)*p=Peer{};for(auto &pending:subscriptions)if(pending.connection==event->disconnect.conn.conn_handle)pending=Pending{};}
    else if(event->type==BLE_GAP_EVENT_SUBSCRIBE&&event->subscribe.attr_handle==input_handle){
        auto *p=peer(event->subscribe.conn_handle);if(!p)for(auto &pending:subscriptions)if(pending.connection==0xffff||pending.connection==event->subscribe.conn_handle){pending={event->subscribe.conn_handle,(bool)event->subscribe.cur_notify};break;}
        if(p){p->subscribed=event->subscribe.cur_notify;refresh(*p);}
        ESP_LOGI("monitor_wake","BLE_SUBSCRIBE conn=%u notify=%d",event->subscribe.conn_handle,event->subscribe.cur_notify);
    }else if(event->type==BLE_GAP_EVENT_ENC_CHANGE||event->type==BLE_GAP_EVENT_IDENTITY_RESOLVED){
        uint16_t connection=event->type==BLE_GAP_EVENT_ENC_CHANGE?event->enc_change.conn_handle:event->identity_resolved.conn_handle;
        auto *p=peer(connection);if(p){refresh(*p);
            if(event->type==BLE_GAP_EVENT_ENC_CHANGE){
                ESP_LOGI("monitor_wake","BLE_SECURITY conn=%u status=%d encrypted=%d bonded=%d",connection,event->enc_change.status,p->encrypted,p->bonded);
                if(event->enc_change.status&&!p->encrypted)ble_gap_terminate(connection,BLE_ERR_REM_USER_CONN_TERM);
            }
            for(int i=0;i<state.bond_count;i++){char known[18];address(state.bonds[i],known);if(!strcmp(known,p->address))p->known=true;}
            if(event->type==BLE_GAP_EVENT_ENC_CHANGE&&p->encrypted&&!p->known&&!p->allowed&&!pairing_open()){
                ble_gap_conn_desc d;if(!ble_gap_conn_find(connection,&d))ble_store_util_delete_peer(&d.peer_id_addr);
                ble_gap_terminate(connection,BLE_ERR_REM_USER_CONN_TERM);
            }
        }bonds();
    }else if(event->type==BLE_GAP_EVENT_REPEAT_PAIRING){
        // Replace only the requesting peer's stale key, only during explicit pairing.
        ble_gap_conn_desc d;int result=ble_gap_conn_find(event->repeat_pairing.conn_handle,&d);
        if(!result&&pairing_open()){
            result=ble_store_util_delete_peer(&d.peer_id_addr);bonds();publish();
            return result?BLE_GAP_REPEAT_PAIRING_IGNORE:BLE_GAP_REPEAT_PAIRING_RETRY;
        }
        return BLE_GAP_REPEAT_PAIRING_IGNORE;
    }
    publish();return 0;
}
void advertise(ble_npl_event *);
int missing_bonds(){
    int missing=0;
    for(int i=0;i<state.bond_count;i++){
        bool connected=false;
        for(auto &p:state.peers)if(p.used&&p.identity.type==state.bonds[i].type&&!memcmp(p.identity.val,state.bonds[i].val,6))connected=true;
        if(!connected)missing++;
    }
    return missing;
}
void refresh_reconnect_advertising(){
    if(!state.ready||pairing_open()||state.busy||!missing_bonds())return;
    state.reconnect_attempts++;next_reconnect=esp_timer_get_time()+30000000;
    int result=ble_gap_adv_stop();state.reconnect_error=result==BLE_HS_EALREADY?0:result;
    if(state.reconnect_error)return;
    state.advertising=false;next_advertise=esp_timer_get_time()+200000;
    ESP_LOGI("monitor_wake","BLE_RECONNECT_REFRESH missing=%d attempt=%u",missing_bonds(),state.reconnect_attempts);
}
void poll_reconnect(){
    if(!state.ready||pairing_open()||!missing_bonds()){next_reconnect=0;return;}
    int64_t now=esp_timer_get_time();
    if(!next_reconnect)next_reconnect=now+30000000;
    if(now>=next_reconnect&&!state.busy)refresh_reconnect_advertising();
}
void start_sequence(const Command &command){
    sequence=Sequence{};sequence.active=true;sequence.parallel=command.parallel;
    sequence.count=command.count;sequence.epoch=command.epoch;
    state.busy=true;state.presses=state.releases=state.errors=0;
    state.wake_count=command.count;state.wake_parallel=command.parallel;state.wake_cancelled=false;state.wake_epoch=command.epoch;
    for(unsigned i=0;i<command.count;i++){
        sequence.targets[i]=command.targets[i];auto &p=state.peers[command.targets[i].slot];
        sequence.valid[i]=ready(p)&&p.generation==command.targets[i].generation;
        state.wake[i]=WakeResult{};snprintf(state.wake[i].address,sizeof state.wake[i].address,"%s",p.address);
        if(!sequence.valid[i]){state.wake[i].errors++;state.errors++;}
    }
}
void release_target(unsigned i){
    auto &target=sequence.targets[i];auto &p=state.peers[target.slot];
    if(sequence.down[i]&&p.used&&p.generation==target.generation){
        if(ready(p)&&!send(p,false)){state.releases++;state.wake[i].releases++;state.wake[i].last_release=esp_timer_get_time();}
        else ble_gap_terminate(p.connection,BLE_ERR_REM_USER_CONN_TERM);
    }
    sequence.down[i]=false;
}
void step_sequence(){
    if(!sequence.active)return;
    if(sequence.epoch&&sequence.epoch!=controller_input_generation()){
        for(unsigned i=0;i<sequence.count;i++)release_target(i);
        sequence.active=false;state.busy=false;state.wake_cancelled=true;return;
    }
    if(esp_timer_get_time()<sequence.next)return;
    bool down=!(sequence.phase&1);
    unsigned begin=sequence.parallel?0:sequence.index,end=sequence.parallel?sequence.count:sequence.index+1;
    for(unsigned i=begin;i<end;i++){
        if(!sequence.valid[i])continue;
        auto &target=sequence.targets[i];auto &p=state.peers[target.slot];
        if(!ready(p)||p.generation!=target.generation){release_target(i);sequence.valid[i]=false;state.errors++;state.wake[i].errors++;continue;}
        int result=send(p,down);
        if(result){release_target(i);sequence.valid[i]=false;state.errors++;state.wake[i].errors++;continue;}
        sequence.down[i]=down;
        if(down){
            if(!state.wake[i].presses)state.wake[i].first_press=esp_timer_get_time();
            state.presses++;state.wake[i].presses++;indicator_ble_sent();
        }else {state.releases++;state.wake[i].releases++;state.wake[i].last_release=esp_timer_get_time();}
    }
    sequence.phase++;sequence.next=esp_timer_get_time()+(down?100000:400000);
    if(sequence.phase==10){
        if(!sequence.parallel&&sequence.index+1<sequence.count){sequence.index++;sequence.phase=0;sequence.next=0;}
        else {
            sequence.active=false;state.busy=false;
            ESP_LOGI("monitor_wake","BLE_WAKE_FINISHED targets=%u parallel=%d presses=%u releases=%u errors=%u",sequence.count,sequence.parallel,state.presses,state.releases,state.errors);
        }
    }
}
void pump(ble_npl_event *){
    advertise(nullptr);
    if(!state.ready){state.ready=input_handle&&ble_hs_synced();bonds();}
    // Match the working bt-wakeup firmware: let the central restore encryption
    // first, then request security once. Waiting for a Report read/CCCD write
    // can deadlock pairing with macOS; repeated requests can time out.
    for(auto &p:state.peers){
        if(!p.used||p.security_requested||esp_timer_get_time()-p.connected_at<1000000)continue;
        refresh(p);
        if(p.encrypted||(!p.known&&!p.allowed))continue;
        p.security_requested=true;int result=ble_gap_security_initiate(p.connection);
        ESP_LOGI("monitor_wake","BLE_SECURITY_REQUEST conn=%u result=%d",p.connection,result);
        if(result&&result!=BLE_HS_EALREADY)ble_gap_terminate(p.connection,BLE_ERR_REM_USER_CONN_TERM);
    }
    Command command;
    if(!sequence.active&&xQueueReceive(commands,&command,0)==pdTRUE){
        if(!command.epoch||command.epoch==controller_input_generation())start_sequence(command);
    }
    step_sequence();
    if(!sequence.active)for(auto &p:state.peers)if(ready(p)&&!p.name[0]&&p.name_attempts<3&&esp_timer_get_time()>=p.name_next){
        p.name_attempts++;p.name_next=esp_timer_get_time()+3000000;
        ble_uuid16_t name_uuid=BLE_UUID16_INIT(0x2a00);
        ble_gattc_read_by_uuid(p.connection,1,0xffff,(ble_uuid_t*)&name_uuid,peer_name,(void*)(uintptr_t)p.generation);
        break;
    }
    poll_reconnect();
    publish();
    // GAP events still publish immediately. Keep the 20 ms cadence during HID delivery.
    ble_npl_callout_reset(&pump_timer,ble_npl_time_ms_to_ticks32(sequence.active ? 20 : 100));
}
void advertise(ble_npl_event *) {
    if(!ble_hs_synced())return;
    if(esp_timer_get_time()<next_advertise)return;
    next_advertise=esp_timer_get_time()+500000;
    bonds();
    if(!pairing_open()&&!missing_bonds()){
        if(ble_gap_adv_active())ble_gap_adv_stop();
        state.advertising=false;return;
    }
    if(ble_gap_adv_active()){
        if(advertised_pairing==pairing_open()){state.advertising=true;return;}
        // Rebuild filtering after the explicit pairing window changes, without
        // touching any live connection. Restart from a later host event.
        int result=ble_gap_adv_stop();if(result&&result!=BLE_HS_EALREADY)return;
        state.advertising=false;next_advertise=esp_timer_get_time()+200000;return;
    }
    state.advertising=false;
    unsigned connected=0;for(auto &p:state.peers)if(p.used)connected++;
    if(connected>=MAX_PEERS)return;
    if(!pairing_open()&&!state.bond_count)return;
    // Saved peers resolve our private address using the persisted local IRK.
    // Explicit new pairing keeps the public identity advertisement.
    uint8_t own_type;if(ble_hs_id_infer_auto(pairing_open()?0:1,&own_type))return;
    ble_hs_adv_fields fields={};fields.flags=BLE_HS_ADV_F_DISC_GEN|BLE_HS_ADV_F_BREDR_UNSUP;
    fields.name=(uint8_t*)ble_svc_gap_device_name();fields.name_len=strlen(ble_svc_gap_device_name());fields.name_is_complete=1;
    fields.uuids16=&hid_uuid;fields.num_uuids16=1;fields.uuids16_is_complete=1;
    fields.appearance=0x03c1;fields.appearance_is_present=1;
    ble_gap_adv_set_fields(&fields);
    ble_gap_adv_params params={};params.conn_mode=BLE_GAP_CONN_MODE_UND;params.disc_mode=BLE_GAP_DISC_MODE_GEN;
    params.itvl_min=BLE_GAP_ADV_ITVL_MS(20);params.itvl_max=BLE_GAP_ADV_ITVL_MS(20);
    ble_addr_t missing[4];unsigned missing_count=0;
    for(int i=0;i<state.bond_count;i++){
        bool connected=false;
        for(auto &p:state.peers)if(p.used&&p.identity.type==state.bonds[i].type&&!memcmp(p.identity.val,state.bonds[i].val,6))connected=true;
        if(!connected)missing[missing_count++]=state.bonds[i];
    }
    bool directed=!pairing_open()&&missing_count&&!(advertising_round++%2);
    const ble_addr_t *destination=nullptr;
    state.directed=directed;state.reconnect_target[0]=0;
    if(directed){
        destination=&missing[(state.directed_attempts++)%missing_count];
        address(*destination,state.reconnect_target);
        params.conn_mode=BLE_GAP_CONN_MODE_DIR;params.disc_mode=BLE_GAP_DISC_MODE_NON;
    }else if(!pairing_open()){
        int result=ble_gap_wl_set(missing,missing_count);
        if(result){state.reconnect_error=result;return;}
        params.filter_policy=BLE_HCI_ADV_FILT_CONN;
    }
    // Alternate a saved-peer directed invitation with undirected fallback.
    // Each finite procedure expires on the host queue; live links are untouched.
    int duration=pairing_open()?BLE_HS_FOREVER:2000;
    int result=ble_gap_adv_start(own_type,destination,duration,&params,gap,nullptr);
    state.reconnect_error=result;state.advertising=!result||result==BLE_HS_EALREADY;advertised_pairing=pairing_open();
    if(result&&result!=BLE_HS_EALREADY)ESP_LOGW("monitor_wake","advertising error=%d",result);
}
void on_ble_sync(){
    initialized=true;state.ready=input_handle;publish();
    ble_npl_callout_init(&pump_timer,nimble_port_get_dflt_eventq(),pump,nullptr);
    ble_npl_callout_reset(&pump_timer,ble_npl_time_ms_to_ticks32(20));
    ESP_LOGI("monitor_wake","HID_READY input_handle=%u",input_handle);
}
void host(void *){nimble_port_run();nimble_port_freertos_deinit();}

}
esp_err_t wake_configure(){
    commands=xQueueCreate(4,sizeof(Command));if(!commands)return ESP_ERR_NO_MEM;
    const ble_uuid_t *uuids[]={(ble_uuid_t*)&info_uuid,(ble_uuid_t*)&map_uuid,(ble_uuid_t*)&control_uuid,(ble_uuid_t*)&report_uuid};
    // macOS can finish HID discovery before the delayed security request. If
    // it reads the HID description on an unencrypted link, BTLEServer refuses
    // to create the keyboard, leaving native auto-reconnect disabled.
    // Enforce security in ATT (as NimBLE's HID service does at SM level 2),
    // before access() is called, so the central encrypts and retries discovery.
    for(unsigned i=0;i<4;i++){
        characteristics[i].uuid=uuids[i];characteristics[i].access_cb=access;characteristics[i].arg=(void*)(uintptr_t)i;
        characteristics[i].flags=i==2?BLE_GATT_CHR_F_WRITE_NO_RSP|BLE_GATT_CHR_F_WRITE_ENC:
                                      BLE_GATT_CHR_F_READ|BLE_GATT_CHR_F_READ_ENC;
    }
    characteristics[3].flags|=BLE_GATT_CHR_F_NOTIFY|BLE_GATT_CHR_F_NOTIFY_INDICATE_ENC;characteristics[3].val_handle=&input_handle;
    descriptors[0].uuid=(ble_uuid_t*)&reference_uuid;descriptors[0].att_flags=BLE_ATT_F_READ|BLE_ATT_F_READ_ENC;descriptors[0].access_cb=access;descriptors[0].arg=(void*)4;characteristics[3].descriptors=descriptors;
    ble_gatt_svc_def service={};service.type=BLE_GATT_SVC_TYPE_PRIMARY;service.uuid=(ble_uuid_t*)&hid_uuid;service.characteristics=characteristics;
    static ble_gatt_svc_def services[2]={};services[0]=service;
    ESP_ERROR_CHECK(nimble_port_init());
    ble_svc_gap_init();ble_svc_gatt_init();
#if CONFIG_IDF_TARGET_ESP32C3
    ble_svc_gap_device_name_set("OpenDDPM C3");
#else
    ble_svc_gap_device_name_set("OpenDDPM Wake");
#endif
    ble_svc_gap_device_appearance_set(0x03c1);
    ble_hs_cfg.sm_bonding=1;ble_hs_cfg.sm_mitm=0;ble_hs_cfg.sm_io_cap=BLE_HS_IO_NO_INPUT_OUTPUT;
    ble_hs_cfg.sm_our_key_dist=BLE_SM_PAIR_KEY_DIST_ENC|BLE_SM_PAIR_KEY_DIST_ID;
    ble_hs_cfg.sm_their_key_dist=BLE_SM_PAIR_KEY_DIST_ENC|BLE_SM_PAIR_KEY_DIST_ID;
    ble_hs_cfg.sync_cb=on_ble_sync;ble_store_config_init();
    int result=ble_gatts_count_cfg(services);if(!result)result=ble_gatts_add_svcs(services);
    return result?ESP_FAIL:ESP_OK;
}
void wake_start(){nimble_port_freertos_init(host);}

bool wake_pairing(){pairing_until.store(esp_timer_get_time()+120000000LL);return true;}
bool wake_request(unsigned slot,unsigned generation){
    auto current=copy();if(slot>=MAX_PEERS||current.busy||!ready(current.peers[slot])||current.peers[slot].generation!=generation)return false;
    Command command{};command.targets[0]={slot,generation};command.count=1;return xQueueSend(commands,&command,0)==pdTRUE;
}
cJSON *wake_status(){
    auto current=copy();cJSON *reply=cJSON_CreateObject();cJSON_AddBoolToObject(reply,"ok",true);cJSON_AddBoolToObject(reply,"ble_ready",current.ready);
    cJSON_AddBoolToObject(reply,"pairing",pairing_open());cJSON_AddBoolToObject(reply,"wake_busy",current.busy);
    cJSON_AddNumberToObject(reply,"presses",current.presses);cJSON_AddNumberToObject(reply,"releases",current.releases);cJSON_AddNumberToObject(reply,"errors",current.errors);
    cJSON_AddBoolToObject(reply,"advertising",current.advertising);cJSON_AddNumberToObject(reply,"reconnectAttempts",current.reconnect_attempts);
    cJSON_AddNumberToObject(reply,"reconnectError",current.reconnect_error);cJSON_AddNumberToObject(reply,"lastDisconnect",current.last_disconnect);
    cJSON_AddNumberToObject(reply,"connectFailures",current.connect_failures);cJSON_AddNumberToObject(reply,"lastConnectStatus",current.last_connect_status);
    cJSON_AddBoolToObject(reply,"reconnectDirected",current.directed);cJSON_AddNumberToObject(reply,"directedAttempts",current.directed_attempts);cJSON_AddStringToObject(reply,"reconnectTarget",current.reconnect_target);
    cJSON_AddBoolToObject(reply,"wakeParallel",current.wake_parallel);cJSON_AddBoolToObject(reply,"wakeCancelled",current.wake_cancelled);cJSON_AddNumberToObject(reply,"wakeEpoch",current.wake_epoch);
    cJSON *targets=cJSON_AddArrayToObject(reply,"wakeTargets");
    for(unsigned i=0;i<current.wake_count;i++){
        auto &target=current.wake[i];cJSON *item=cJSON_CreateObject();cJSON_AddStringToObject(item,"address",target.address);
        cJSON_AddNumberToObject(item,"presses",target.presses);cJSON_AddNumberToObject(item,"releases",target.releases);cJSON_AddNumberToObject(item,"errors",target.errors);
        cJSON_AddNumberToObject(item,"firstPressUs",target.first_press);cJSON_AddNumberToObject(item,"lastReleaseUs",target.last_release);cJSON_AddItemToArray(targets,item);
    }
    cJSON *paired=cJSON_AddArrayToObject(reply,"paired"),*bonded=cJSON_AddArrayToObject(reply,"bonds"),*devices=cJSON_AddArrayToObject(reply,"devices");
    for(int i=0;i<current.bond_count;i++){char formatted[18];address(current.bonds[i],formatted);cJSON_AddItemToArray(paired,cJSON_CreateString(formatted));cJSON *b=cJSON_CreateObject();cJSON_AddStringToObject(b,"address",formatted);cJSON_AddItemToArray(bonded,b);}
    for(unsigned i=0;i<MAX_PEERS;i++){auto &p=current.peers[i];if(!p.used)continue;cJSON *d=cJSON_CreateObject();cJSON_AddNumberToObject(d,"slot",i);cJSON_AddNumberToObject(d,"generation",p.generation);cJSON_AddStringToObject(d,"address",p.address);if(p.name[0])cJSON_AddStringToObject(d,"name",p.name);cJSON_AddBoolToObject(d,"encrypted",p.encrypted);cJSON_AddBoolToObject(d,"bonded",p.bonded);cJSON_AddBoolToObject(d,"subscribed",p.subscribed);cJSON_AddBoolToObject(d,"security_requested",p.security_requested);cJSON_AddBoolToObject(d,"ready",ready(p));cJSON_AddItemToArray(devices,d);}
    return reply;
}
bool wake_targets(const char *const *addresses,unsigned count,bool parallel,uint32_t epoch){
    if(count>2)return false;
    auto current=copy();Command command{};command.parallel=parallel;command.epoch=epoch;bool complete=true;
    for(unsigned n=0;n<count;n++){
        bool found=false;
        for(unsigned i=0;i<MAX_PEERS;i++)if(ready(current.peers[i])&&!strcasecmp(addresses[n],current.peers[i].address)){
            bool duplicate=false;for(unsigned j=0;j<command.count;j++)if(command.targets[j].slot==i)duplicate=true;
            if(!duplicate)command.targets[command.count++]={i,current.peers[i].generation};
            found=true;break;
        }
        if(!found)complete=false;
    }
    if(command.count&&xQueueSend(commands,&command,0)!=pdTRUE)return false;
    return complete;
}
bool wake_address(const char *address){return wake_targets(&address,1,false,0);}
