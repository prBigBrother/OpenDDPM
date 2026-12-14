#!/usr/bin/env python3
"""Exercise the native S3's actual reconnect policy using clock/radio stubs."""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
source = (root / 'firmware/monitor-controller/homekit-controller/main/wake.cpp').read_text()
policy = source[source.index('int missing_bonds(){'):source.index('void start_sequence(')]
harness = r'''
#include <cassert>
#include <cstdint>
#include <cstring>
#define BLE_HS_EALREADY 2
#define ESP_LOGI(...) ((void)0)
struct Address { uint8_t type=0, val[6]={}; };
struct Peer { bool used=false; Address identity; unsigned connection=0; };
struct State {
  bool ready=false,busy=false,advertising=false;
  int bond_count=0,reconnect_error=0;
  unsigned reconnect_attempts=0;
  Address bonds[4]; Peer peers[3];
} state;
int64_t now=0,next_advertise=0,next_reconnect=0;
bool pairing=false;
int stops=0,stop_result=0;
int64_t esp_timer_get_time(){return now;}
bool pairing_open(){return pairing;}
int ble_gap_adv_stop(){stops++;return stop_result;}
'''
checks = r'''
int main(){
 state.ready=true;state.bond_count=2;
 state.bonds[0].val[0]=1;state.bonds[1].val[0]=2;
 state.peers[0].used=true;state.peers[0].identity=state.bonds[0];state.peers[0].connection=77;
 assert(missing_bonds()==1);
 now=100000000;poll_reconnect();assert(next_reconnect==130000000&&stops==0);
 now=129999999;poll_reconnect();assert(stops==0);
 now++;poll_reconnect();assert(stops==1&&state.reconnect_attempts==1);
 assert(next_advertise==130200000&&next_reconnect==160000000);
 assert(state.peers[0].used&&state.peers[0].connection==77);
 state.busy=true;now=160000000;poll_reconnect();assert(stops==1);
 state.busy=false;poll_reconnect();assert(stops==2);
 pairing=true;now=190000000;poll_reconnect();assert(stops==2&&next_reconnect==0);
 pairing=false;poll_reconnect();assert(next_reconnect==220000000);
 state.peers[1].used=true;state.peers[1].identity=state.bonds[1];
 poll_reconnect();assert(missing_bonds()==0&&next_reconnect==0&&stops==2);
 // Same octets with a different address type must not match a saved identity.
 state.peers[1].identity.type=1;assert(missing_bonds()==1);
 stop_result=9;refresh_reconnect_advertising();assert(stops==3&&state.reconnect_error==9);
 assert(state.peers[0].used&&state.peers[0].connection==77);
 stop_result=BLE_HS_EALREADY;refresh_reconnect_advertising();assert(state.reconnect_error==0);
 state.ready=false;poll_reconnect();assert(next_reconnect==0);
}
'''
with tempfile.TemporaryDirectory(prefix='openddpm-ble-retry-') as directory:
    path = Path(directory) / 'retry.cpp'
    executable = Path(directory) / 'check'
    path.write_text(harness + policy + checks)
    subprocess.run(['c++', '-std=c++17', '-Wall', '-Wextra', '-Werror', str(path), '-o', str(executable)], check=True)
    subprocess.run([str(executable)], check=True)
print('PASS: actual S3 retry timing, 200 ms pause, live-link preservation, pairing/wake gates and address types')
