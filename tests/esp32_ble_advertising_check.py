#!/usr/bin/env python3
"""Run the native advertiser with radio stubs: saved-peer retries must preserve live links."""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
source = (root / 'firmware/monitor-controller/homekit-controller/main/wake.cpp').read_text()
missing = source[source.index('int missing_bonds(){'):source.index('void refresh_reconnect_advertising(){')]
advertising = source[source.index('void advertise(ble_npl_event *) {'):source.index('void on_ble_sync(){')]
harness = r'''
#include <cassert>
#include <cstdint>
#include <cstring>
#define ESP_LOGW(...) ((void)0)
#define BLE_HS_ADV_F_DISC_GEN 1
#define BLE_HS_ADV_F_BREDR_UNSUP 2
#define BLE_GAP_CONN_MODE_UND 2
#define BLE_GAP_CONN_MODE_DIR 1
#define BLE_GAP_DISC_MODE_GEN 2
#define BLE_GAP_DISC_MODE_NON 0
#define BLE_GAP_ADV_ITVL_MS(x) (x)
#define BLE_HCI_ADV_FILT_CONN 2
#define BLE_HS_FOREVER -1
#define BLE_HS_EALREADY 2
constexpr unsigned MAX_PEERS=3;
struct ble_addr_t{uint8_t type=0,val[6]={};};
struct ble_npl_event{};
struct Peer{bool used=false;ble_addr_t identity;unsigned connection=0;};
struct State{Peer peers[3];ble_addr_t bonds[4];int bond_count=0,reconnect_error=0;bool advertising=false,directed=false;char reconnect_target[18]={};unsigned directed_attempts=0;}state;
struct ble_hs_adv_fields{int flags=0;uint8_t *name=nullptr;int name_len=0,name_is_complete=0;unsigned *uuids16=nullptr;int num_uuids16=0,uuids16_is_complete=0,appearance=0,appearance_is_present=0;};
struct ble_gap_adv_params{int conn_mode=0,disc_mode=0,itvl_min=0,itvl_max=0,filter_policy=0;};
int64_t now=1000000,next_advertise=0;bool active=false,pairing=false,advertised_pairing=false;
unsigned advertising_round=0,hid_uuid=0;int starts=0,stops=0,duration=0,privacy=-1,allowed=0;
ble_addr_t destination,allowlist[4];bool has_destination=false;ble_gap_adv_params parameters;
bool ble_hs_synced(){return true;}int64_t esp_timer_get_time(){return now;}
void bonds(){}bool pairing_open(){return pairing;}bool ble_gap_adv_active(){return active;}
int ble_gap_adv_stop(){active=false;stops++;return 0;}
int ble_hs_id_infer_auto(int p,uint8_t *type){privacy=p;*type=p?2:0;return 0;}
void address(const ble_addr_t &,char *out){out[0]='T';out[1]=0;}
const char *configured_name="OpenDDPM Wake";
const char *ble_svc_gap_device_name(){return configured_name;}
int ble_gap_adv_set_fields(ble_hs_adv_fields *fields){
 assert(!strcmp((const char*)fields->name,configured_name));
 assert(fields->name_len==(int)strlen(configured_name)&&fields->name_is_complete);return 0;
}
int ble_gap_wl_set(ble_addr_t *a,unsigned n){allowed=n;memcpy(allowlist,a,n*sizeof(*a));return 0;}
int gap(void*,void*){return 0;}
int ble_gap_adv_start(uint8_t,const ble_addr_t *a,int d,const ble_gap_adv_params *p,int(*)(void*,void*),void*){
 active=true;starts++;duration=d;parameters=*p;has_destination=a;if(a)destination=*a;return 0;
}
'''
checks = r'''
int main(){
 state.bond_count=2;state.bonds[0].val[0]=1;state.bonds[1].val[0]=2;
 advertise(nullptr);assert(starts==1&&has_destination&&destination.val[0]==1&&duration==2000&&privacy==1);
 assert(parameters.conn_mode==BLE_GAP_CONN_MODE_DIR);
 active=false;now+=2100000;advertise(nullptr);
 assert(starts==2&&!has_destination&&allowed==2&&duration==2000&&parameters.filter_policy==BLE_HCI_ADV_FILT_CONN);
 state.peers[0].used=true;state.peers[0].identity=state.bonds[0];state.peers[0].connection=77;
 active=false;now+=2100000;advertise(nullptr);assert(destination.val[0]==2);
 active=false;now+=2100000;advertise(nullptr);assert(allowed==1&&allowlist[0].val[0]==2);
 assert(state.peers[0].connection==77); // Advertising policy never disconnects an established link.
 state.peers[1].used=true;state.peers[1].identity=state.bonds[1];now+=500000;advertise(nullptr);
 assert(!active&&stops==1);int before=starts;now+=500000;advertise(nullptr);assert(starts==before);
 configured_name="OpenDDPM C3";
 pairing=true;now+=500000;advertise(nullptr);assert(active&&!has_destination&&duration==BLE_HS_FOREVER&&privacy==0);
 assert(!parameters.filter_policy); // New pairing remains explicit and discoverable.
}
'''
with tempfile.TemporaryDirectory(prefix='openddpm-advertising-') as directory:
    path = Path(directory) / 'advertising.cpp'
    executable = Path(directory) / 'check'
    path.write_text(harness + missing + advertising + checks)
    subprocess.run(['c++', '-std=c++17', '-Wall', '-Wextra', '-Werror', str(path), '-o', str(executable)], check=True)
    subprocess.run([str(executable)], check=True)
print('PASS: actual saved-peer directed/fallback advertising, privacy, explicit pairing and live-link preservation')
