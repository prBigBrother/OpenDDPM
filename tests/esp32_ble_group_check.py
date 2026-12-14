#!/usr/bin/env python3
"""Exercise actual native BLE sequencing with clock/radio stubs, not a copied scheduler."""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
source = (root / 'firmware/monitor-controller/homekit-controller/main/wake.cpp').read_text()
types = source[source.index('struct Target {'):source.index('bool pairing_open(){')]
code = source[source.index('void start_sequence('):source.index('void pump(ble_npl_event *){')]
harness = r'''
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <vector>
#define ESP_LOGI(...) ((void)0)
#define BLE_ERR_REM_USER_CONN_TERM 1
using QueueHandle_t=void*;
struct Peer {bool used=true,ok=true;unsigned generation=1,connection=0;char address[18]="test";} ;
struct WakeResult {char address[18]={};unsigned presses=0,releases=0,errors=0;int64_t first_press=0,last_release=0;};
struct State {Peer peers[3];WakeResult wake[2];unsigned wake_count=0,presses=0,releases=0,errors=0;bool busy=false,wake_parallel=false,wake_cancelled=false;uint32_t wake_epoch=0;} state;
int64_t now=1000000;uint32_t epoch=7;int failed_connection=-1,terminations=0;
struct Report {unsigned connection;bool down;int64_t at;};std::vector<Report> reports;
int64_t esp_timer_get_time(){return now;}
uint32_t controller_input_generation(){return epoch;}
bool ready(const Peer &p){return p.used&&p.ok;}
int send(Peer &p,bool down){if(int(p.connection)==failed_connection)return 9;reports.push_back({p.connection,down,now});return 0;}
void indicator_ble_sent(){}
void ble_gap_terminate(unsigned,int){terminations++;}
'''
checks = r'''
void reset(){state=State{};state.peers[0].connection=10;state.peers[1].connection=11;now=1000000;epoch=7;failed_connection=-1;terminations=0;reports.clear();}
void finish(){for(unsigned n=0;n<300&&sequence.active;n++){step_sequence();now+=20000;}assert(!sequence.active&&!state.busy);}
Command group(bool parallel){Command c{};c.count=2;c.targets[0]={0,1};c.targets[1]={1,1};c.parallel=parallel;c.epoch=7;return c;}
int main(){
 reset();start_sequence(group(true));finish();
 assert(state.presses==10&&state.releases==10&&state.errors==0);
 assert(state.wake[0].first_press==state.wake[1].first_press);
 assert(state.wake[0].last_release==state.wake[1].last_release);
 assert(now-1000000>=2100000&&now-1000000<2300000);
 for(unsigned i=0;i<2;i++)assert(state.wake[i].presses==5&&state.wake[i].releases==5);
 reset();start_sequence(group(false));finish();
 assert(state.wake[1].first_press>state.wake[0].last_release);
 assert(now-1000000>=4200000&&now-1000000<4600000);
 reset();start_sequence(group(true));step_sequence();assert(reports.size()==2&&reports[0].down&&reports[1].down);
 epoch++;step_sequence();assert(!sequence.active&&state.wake_cancelled&&reports.size()==4);
 assert(!reports[2].down&&!reports[3].down); // Release both held modifiers on supersession.
 reset();start_sequence(group(true));step_sequence();state.peers[0].generation++;
 now+=100000;step_sequence();finish();
 assert(state.wake[0].errors==1&&state.wake[1].presses==5&&state.wake[1].releases==5);
 for(const auto &r:reports)if(r.connection==10)assert(r.at==1000000&&r.down); // Never target a reused connection.
 reset();failed_connection=10;start_sequence(group(true));finish();
 assert(state.errors==1&&state.wake[1].presses==5&&state.wake[1].releases==5);
}
'''
with tempfile.TemporaryDirectory(prefix='openddpm-ble-group-') as directory:
    path = Path(directory) / 'group.cpp'
    executable = Path(directory) / 'check'
    path.write_text(harness + types + code + checks)
    subprocess.run(['c++', '-std=c++17', '-Wall', '-Wextra', '-Werror', str(path), '-o', str(executable)], check=True)
    subprocess.run([str(executable)], check=True)
print('PASS: actual BLE parallel/sequential timing, explicit releases, supersession, generation reuse and partial failure')
