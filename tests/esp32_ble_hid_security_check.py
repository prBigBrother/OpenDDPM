#!/usr/bin/env python3
"""Check the actual HID registration: discovery and CCCD writes require encryption.

macOS must not finish reading the HID description before security completes;
otherwise BTLEServer can skip keyboard creation and native auto-reconnect.
"""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
source = (root / 'firmware/monitor-controller/homekit-controller/main/wake.cpp').read_text()
registration = source[source.index('    const ble_uuid_t *uuids[]='):source.index('    ble_gatt_svc_def service={};')]
harness = r'''
#include <cassert>
#include <cstdint>
// Public NimBLE flag values; the firmware build checks the SDK declarations.
constexpr unsigned BLE_GATT_CHR_F_READ=0x0002, BLE_GATT_CHR_F_WRITE_NO_RSP=0x0004,
 BLE_GATT_CHR_F_NOTIFY=0x0010, BLE_GATT_CHR_F_READ_ENC=0x0200,
 BLE_GATT_CHR_F_WRITE_ENC=0x1000, BLE_GATT_CHR_F_NOTIFY_INDICATE_ENC=0x8000;
constexpr unsigned BLE_ATT_F_READ=1, BLE_ATT_F_READ_ENC=4;
struct ble_uuid_t {};
struct ble_gatt_dsc_def {ble_uuid_t *uuid;unsigned att_flags;int access_cb;void *arg;};
struct ble_gatt_chr_def {const ble_uuid_t *uuid;int access_cb;void *arg;unsigned flags;uint16_t *val_handle;ble_gatt_dsc_def *descriptors;};
ble_uuid_t info_uuid,map_uuid,control_uuid,report_uuid,reference_uuid;
ble_gatt_chr_def characteristics[5]={};ble_gatt_dsc_def descriptors[2]={};
uint16_t input_handle;int access;
void configure(){
'''
checks = r'''
}
int main(){
 configure();
 // Enforce ATT permissions for every HID value, before its access callback.
 for(unsigned i: {0u,1u,3u}){
  assert(characteristics[i].flags & BLE_GATT_CHR_F_READ);
  assert(characteristics[i].flags & BLE_GATT_CHR_F_READ_ENC);
 }
 assert(characteristics[2].flags & BLE_GATT_CHR_F_WRITE_NO_RSP);
 assert(characteristics[2].flags & BLE_GATT_CHR_F_WRITE_ENC);
 // NimBLE uses this separate flag to protect the generated CCCD write.
 assert(characteristics[3].flags & BLE_GATT_CHR_F_NOTIFY);
 assert(characteristics[3].flags & BLE_GATT_CHR_F_NOTIFY_INDICATE_ENC);
 assert(characteristics[3].descriptors[0].att_flags & BLE_ATT_F_READ_ENC);
 // Permissions must not alter the existing database's order or report handle.
 assert(characteristics[0].uuid==&info_uuid && characteristics[1].uuid==&map_uuid);
 assert(characteristics[2].uuid==&control_uuid && characteristics[3].uuid==&report_uuid);
 assert(characteristics[3].val_handle==&input_handle);
 assert(!characteristics[4].uuid && !descriptors[1].uuid);
}
'''
with tempfile.TemporaryDirectory(prefix='openddpm-hid-security-') as directory:
    path = Path(directory) / 'security.cpp'
    executable = Path(directory) / 'check'
    path.write_text('#include <initializer_list>\n' + harness + registration + checks)
    subprocess.run(['c++', '-std=c++17', '-Wall', '-Wextra', '-Werror', str(path), '-o', str(executable)], check=True)
    subprocess.run([str(executable)], check=True)
print('PASS: actual HID discovery/control/report/CCCD encryption permissions and unchanged database order')
