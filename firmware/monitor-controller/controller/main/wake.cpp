#include "wake.h"
#include <platform/CHIPDeviceLayer.h>
#include <platform/ESP32/BLEManagerImpl.h>
#include <app/server/Server.h>
#include <app/server/CommissioningWindowManager.h>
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
}
namespace {
constexpr unsigned MAX_PEERS=3;
const uint8_t report_map[]={0x05,0x01,0x09,0x06,0xa1,0x01,0x85,0x01,0x05,0x07,0x19,0xe0,0x29,0xe7,0x15,0x00,0x25,0x01,0x75,0x01,0x95,0x08,0x81,0x02,0x95,0x01,0x75,0x08,0x81,0x01,0x95,0x06,0x75,0x08,0x15,0x00,0x25,0x65,0x05,0x07,0x19,0x00,0x29,0x65,0x81,0x00,0xc0};
ble_uuid16_t hid_uuid=BLE_UUID16_INIT(0x1812),info_uuid=BLE_UUID16_INIT(0x2a4a),map_uuid=BLE_UUID16_INIT(0x2a4b),control_uuid=BLE_UUID16_INIT(0x2a4c),report_uuid=BLE_UUID16_INIT(0x2a4d),reference_uuid=BLE_UUID16_INIT(0x2908);
ble_gatt_chr_def characteristics[5]={};ble_gatt_dsc_def descriptors[2]={};
ble_gap_event_listener listener={};ble_npl_callout pump_timer;
uint16_t input_handle;
struct Pending {uint16_t connection=0xffff;bool notify=false;} subscriptions[MAX_PEERS];
struct Peer { bool used=false,encrypted=false,bonded=false,subscribed=false,known=false,allowed=false;uint16_t connection=0;uint32_t generation=0;char address[18]={}; char name[97]={};unsigned name_attempts=0;int64_t name_next=0; };
struct Snapshot { Peer peers[MAX_PEERS];ble_addr_t bonds[4];int bond_count=0;bool ready=false,busy=false;unsigned presses=0,releases=0,errors=0; } state,snapshot;
portMUX_TYPE snapshot_lock=portMUX_INITIALIZER_UNLOCKED;
std::atomic<int64_t> pairing_until{0};
bool initialized=false;
struct Command {unsigned slot,generation;};QueueHandle_t commands;
struct Sequence {bool active=false,down=false;unsigned slot=0,generation=0,phase=0;int64_t next=0;} sequence;
bool pairing_open(){return esp_timer_get_time()<pairing_until.load();}
void publish(){portENTER_CRITICAL(&snapshot_lock);snapshot=state;portEXIT_CRITICAL(&snapshot_lock);}
Snapshot copy(){portENTER_CRITICAL(&snapshot_lock);auto result=snapshot;portEXIT_CRITICAL(&snapshot_lock);return result;}
void address(const ble_addr_t &a,char output[18]){snprintf(output,18,"%02X:%02X:%02X:%02X:%02X:%02X",a.val[5],a.val[4],a.val[3],a.val[2],a.val[1],a.val[0]);}
Peer *peer(uint16_t connection){for(auto &p:state.peers)if(p.used&&p.connection==connection)return &p;return nullptr;}
void refresh(Peer &p){
    ble_gap_conn_desc d;
    if(ble_gap_conn_find(p.connection,&d))return;
    p.encrypted=d.sec_state.encrypted;p.bonded=d.sec_state.bonded;address(d.peer_id_addr,p.address);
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
        if(p->known||p->allowed||pairing_open())ble_gap_security_initiate(connection);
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
    if(event->type==BLE_GAP_EVENT_CONNECT&&!event->connect.status){
        for(auto &p:state.peers)if(!p.used){
            p=Peer{};p.used=true;p.connection=event->connect.conn_handle;p.generation=esp_random();p.allowed=pairing_open();refresh(p);
            for(auto &pending:subscriptions)if(pending.connection==p.connection){p.subscribed=pending.notify;pending=Pending{};}
            ble_gap_conn_desc d;if(!ble_gap_conn_find(p.connection,&d)){
                ble_store_key_sec key={};key.peer_addr=d.peer_id_addr;ble_store_value_sec value={};
                p.known=ble_store_read_our_sec(&key,&value)==0&&value.ltk_present;
            }break;
        }
    }else if(event->type==BLE_GAP_EVENT_DISCONNECT){auto *p=peer(event->disconnect.conn.conn_handle);if(p)*p=Peer{};for(auto &pending:subscriptions)if(pending.connection==event->disconnect.conn.conn_handle)pending=Pending{};}
    else if(event->type==BLE_GAP_EVENT_SUBSCRIBE&&event->subscribe.attr_handle==input_handle){
        auto *p=peer(event->subscribe.conn_handle);if(!p)for(auto &pending:subscriptions)if(pending.connection==0xffff||pending.connection==event->subscribe.conn_handle){pending={event->subscribe.conn_handle,(bool)event->subscribe.cur_notify};break;}
        if(p){p->subscribed=event->subscribe.cur_notify;refresh(*p);if(!p->encrypted&&(p->known||p->allowed||pairing_open()))ble_gap_security_initiate(p->connection);}
    }else if(event->type==BLE_GAP_EVENT_ENC_CHANGE||event->type==BLE_GAP_EVENT_IDENTITY_RESOLVED){
        uint16_t connection=event->type==BLE_GAP_EVENT_ENC_CHANGE?event->enc_change.conn_handle:event->identity_resolved.conn_handle;
        auto *p=peer(connection);if(p){refresh(*p);
            for(int i=0;i<state.bond_count;i++){char known[18];address(state.bonds[i],known);if(!strcmp(known,p->address))p->known=true;}
            if(event->type==BLE_GAP_EVENT_ENC_CHANGE&&p->encrypted&&!p->known&&!p->allowed&&!pairing_open()){
                ble_gap_conn_desc d;if(!ble_gap_conn_find(connection,&d))ble_store_util_delete_peer(&d.peer_id_addr);
                ble_gap_terminate(connection,BLE_ERR_REM_USER_CONN_TERM);
            }
        }bonds();
    }
    publish();return 0; // Listener never takes ownership of Matter's GAP callback.
}
void pump(ble_npl_event *){
    if(!state.ready){state.ready=input_handle&&ble_hs_synced();bonds();}
    Command command;
    if(!sequence.active&&xQueueReceive(commands,&command,0)==pdTRUE){
        auto &p=state.peers[command.slot];
        if(ready(p)&&p.generation==command.generation){sequence={true,false,command.slot,command.generation,0,0};state.busy=true;state.presses=state.releases=state.errors=0;}
    }
    if(sequence.active&&esp_timer_get_time()>=sequence.next){
        auto &p=state.peers[sequence.slot];bool down=!(sequence.phase&1);
        if(!ready(p)||p.generation!=sequence.generation){sequence.active=false;state.errors++;}
        else {
            int result=send(p,down);
            if(result){state.errors++;if(sequence.down&&send(p,false))ble_gap_terminate(p.connection,BLE_ERR_REM_USER_CONN_TERM);sequence.active=false;}
            else {sequence.down=down;if(down)state.presses++;else state.releases++;sequence.phase++;sequence.active=sequence.phase<10;sequence.next=esp_timer_get_time()+(down?100000:400000);}
        }
        if(!sequence.active){state.busy=false;ESP_LOGI("monitor_wake","BLE_WAKE_FINISHED presses=%u releases=%u errors=%u (BLE stack delivery)",state.presses,state.releases,state.errors);}
    }
    if(!sequence.active)for(auto &p:state.peers)if(ready(p)&&!p.name[0]&&p.name_attempts<3&&esp_timer_get_time()>=p.name_next){
        p.name_attempts++;p.name_next=esp_timer_get_time()+3000000;
        ble_uuid16_t name_uuid=BLE_UUID16_INIT(0x2a00);
        ble_gattc_read_by_uuid(p.connection,1,0xffff,(ble_uuid_t*)&name_uuid,peer_name,(void*)(uintptr_t)p.generation);
        break;
    }
    publish();ble_npl_callout_reset(&pump_timer,ble_npl_time_ms_to_ticks32(20));
}
void maintain(chip::System::Layer *layer,void *){
    if(!initialized&&ble_hs_synced()){
        initialized=true;ble_hs_cfg.sm_mitm=0;ble_hs_cfg.sm_io_cap=BLE_HS_IO_NO_INPUT_OUTPUT;
        ble_gap_event_listener_register(&listener,gap,nullptr);
        ble_svc_gap_device_appearance_set(0x03c1);
        ble_npl_callout_init(&pump_timer,nimble_port_get_dflt_eventq(),pump,nullptr);
        ble_npl_callout_reset(&pump_timer,ble_npl_time_ms_to_ticks32(20));
        ESP_LOGI("monitor_wake","HID_READY input_handle=%u; pairing closed by default",input_handle);
    }
    auto current=copy();
    if(initialized&&(pairing_open()||current.bond_count>0))chip::DeviceLayer::ConnectivityMgr().SetBLEAdvertisingEnabled(true);
    layer->StartTimer(chip::System::Clock::Seconds32(1),maintain,nullptr);
}
}
esp_err_t wake_configure(){
    commands=xQueueCreate(4,sizeof(Command));if(!commands)return ESP_ERR_NO_MEM;
    const ble_uuid_t *uuids[]={(ble_uuid_t*)&info_uuid,(ble_uuid_t*)&map_uuid,(ble_uuid_t*)&control_uuid,(ble_uuid_t*)&report_uuid};
    for(unsigned i=0;i<4;i++){characteristics[i].uuid=uuids[i];characteristics[i].access_cb=access;characteristics[i].arg=(void*)(uintptr_t)i;characteristics[i].flags=i==2?BLE_GATT_CHR_F_WRITE_NO_RSP:BLE_GATT_CHR_F_READ;}
    characteristics[3].flags|=BLE_GATT_CHR_F_NOTIFY;characteristics[3].val_handle=&input_handle;
    descriptors[0].uuid=(ble_uuid_t*)&reference_uuid;descriptors[0].att_flags=BLE_ATT_F_READ;descriptors[0].access_cb=access;descriptors[0].arg=(void*)4;characteristics[3].descriptors=descriptors;
    ble_gatt_svc_def service={};service.type=BLE_GATT_SVC_TYPE_PRIMARY;service.uuid=(ble_uuid_t*)&hid_uuid;service.characteristics=characteristics;
    std::vector<ble_gatt_svc_def> services{service};
    if(chip::DeviceLayer::Internal::BLEMgrImpl().ConfigureExtraServices(services,false)!=CHIP_NO_ERROR)return ESP_FAIL;
    const uint8_t response[]={14,9,'O','p','e','n','D','D','P','M',' ','W','a','k','e',3,3,0x12,0x18,3,0x19,0xc1,0x03};
    return chip::DeviceLayer::Internal::BLEMgrImpl().ConfigureScanResponseData(chip::ByteSpan(response,sizeof response))==CHIP_NO_ERROR?ESP_OK:ESP_FAIL;
}
void wake_start(){chip::DeviceLayer::SystemLayer().StartTimer(chip::System::Clock::Seconds32(1),maintain,nullptr);}
bool wake_pairing(){pairing_until.store(esp_timer_get_time()+120000000LL);return true;}
bool wake_request(unsigned slot,unsigned generation){
    auto current=copy();if(slot>=MAX_PEERS||current.busy||!ready(current.peers[slot])||current.peers[slot].generation!=generation)return false;
    Command command{slot,generation};return xQueueSend(commands,&command,0)==pdTRUE;
}
cJSON *wake_status(){
    auto current=copy();cJSON *reply=cJSON_CreateObject();cJSON_AddBoolToObject(reply,"ok",true);cJSON_AddBoolToObject(reply,"ble_ready",current.ready);
    cJSON_AddBoolToObject(reply,"pairing",pairing_open());cJSON_AddBoolToObject(reply,"wake_busy",current.busy);
    cJSON_AddNumberToObject(reply,"presses",current.presses);cJSON_AddNumberToObject(reply,"releases",current.releases);cJSON_AddNumberToObject(reply,"errors",current.errors);
    cJSON *paired=cJSON_AddArrayToObject(reply,"paired"),*bonded=cJSON_AddArrayToObject(reply,"bonds"),*devices=cJSON_AddArrayToObject(reply,"devices");
    for(int i=0;i<current.bond_count;i++){char formatted[18];address(current.bonds[i],formatted);cJSON_AddItemToArray(paired,cJSON_CreateString(formatted));cJSON *b=cJSON_CreateObject();cJSON_AddStringToObject(b,"address",formatted);cJSON_AddItemToArray(bonded,b);}
    for(unsigned i=0;i<MAX_PEERS;i++){auto &p=current.peers[i];if(!p.used)continue;cJSON *d=cJSON_CreateObject();cJSON_AddNumberToObject(d,"slot",i);cJSON_AddNumberToObject(d,"generation",p.generation);cJSON_AddStringToObject(d,"address",p.address);if(p.name[0])cJSON_AddStringToObject(d,"name",p.name);cJSON_AddBoolToObject(d,"ready",ready(p));cJSON_AddItemToArray(devices,d);}
    return reply;
}
bool wake_address(const char *address){
    auto current=copy();
    for(unsigned i=0;i<MAX_PEERS;i++)if(ready(current.peers[i])&&!strcasecmp(address,current.peers[i].address)){
        Command command{i,current.peers[i].generation};return xQueueSend(commands,&command,0)==pdTRUE;
    }
    return false;
}

// Compatibility for the archived Matter prototype; native HomeKit supports groups.
bool wake_targets(const char *const *addresses,unsigned count,bool,uint32_t){
    bool accepted=true;
    for(unsigned i=0;i<count;i++)if(!wake_address(addresses[i]))accepted=false;
    return accepted;
}
