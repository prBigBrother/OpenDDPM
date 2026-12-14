#!/usr/bin/env python3
"""Explicit reversible 50:50 radio check; never run by the ordinary host suite."""
import argparse
import json
import os
from pathlib import Path
import time
import urllib.request
import uuid

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--private-config', type=Path, required=True)
parser.add_argument('--allow-write', action='store_true')
args = parser.parse_args()
if not args.allow_write:
    parser.error('--allow-write is required for temporary monitor changes and BLE Shift reports')
credentials = json.loads(args.private_config.read_text())
directory = args.private_config.parent
base = 'http://' + credentials.get('LAST_IP', 'openddpm-c3.local')


def api(path, body=None):
    request = urllib.request.Request(base + path, data=None if body is None else json.dumps(body).encode(),
        headers={'Authorization': 'Bearer ' + credentials['API_TOKEN'], 'Content-Type': 'application/json'})
    with urllib.request.urlopen(request, timeout=20) as response:
        value = json.load(response)
    if value.get('ok') is False:
        raise RuntimeError(f"{path}: {value.get('error', 'failed')}")
    return value


serial = api('/api/v1/presets')['serial']


def read(code):
    for attempt in range(3):
        try:
            return api('/api/v1/ddc', dict(version=1, requestID=str(uuid.uuid4()),
                operation='read', serial=serial, register=code))['value'] & 255
        except Exception:
            if attempt == 2:
                raise
            time.sleep(.15)


def state():
    return dict(layout=read(0xe9), main=read(0x60), secondary=read(0xe8))


def apply(target):
    reply = api('/api/v1/presets/apply', dict(version=1, requestID=str(uuid.uuid4()), serial=serial, target=target))
    assert reply['verified'] and not reply.get('wakeWarning'), reply
    return reply


ble = api('/api/status')
assert sum(device['ready'] for device in ble['devices']) >= 2, 'Two HID-ready Macs are required'
assert read(0xd6) == 1, 'Activate the monitor before testing DDC timing'
original = state()
target = dict(layout=36, main=25, secondary=15)
changed = False
try:
    changed = True
    reply = apply(target)
    epoch = reply['timing']['inputEpoch']
    end = time.monotonic() + 10
    group = None
    while time.monotonic() < end:
        current = api('/api/status')
        if current['wakeEpoch'] == epoch:
            group = current
            if not current['wake_busy']:
                break
        time.sleep(.01)
    assert group and not group['wake_busy'] and group['wakeParallel'] and not group['wakeCancelled'], group
    targets = group['wakeTargets']
    assert len(targets) == 2 and group['errors'] == 0, group
    for peer in targets:
        assert peer['presses'] == peer['releases'] == 5 and peer['errors'] == 0, peer
        assert peer['firstPressUs'] >= reply['timing']['confirmedUs'], (peer, reply)
    skew = abs(targets[0]['firstPressUs'] - targets[1]['firstPressUs']) / 1000
    duration = (max(peer['lastReleaseUs'] for peer in targets) - min(peer['firstPressUs'] for peer in targets)) / 1000
    assert skew < 50 and 2000 <= duration < 3500, (skew, duration)
    assert state() == target
    print(f'PASS: two Macs, five press/release pairs each, zero errors; start skew {skew:.3f} ms; group {duration:.1f} ms.', flush=True)
    restored = apply(original)
    assert state() == original
    changed = False
    evidence = dict(passed=True, original=original, originalRestored=True, apply=reply,
        group=group, startSkewMs=skew, durationMs=duration, restore=restored)
    path = directory / 'parallel-two-mac-hardware-check.json'
    with os.fdopen(os.open(path, os.O_CREAT | os.O_TRUNC | os.O_WRONLY, 0o600), 'w') as stream:
        json.dump(evidence, stream, indent=2)
    print('PASS: original monitor layout/input registers restored and verified.', flush=True)
finally:
    if changed:
        restored = api('/api/v1/presets/apply', dict(version=1, requestID=str(uuid.uuid4()), serial=serial, target=original))
        assert restored.get('verified') and state() == original, 'Original-state restoration failed'
        print('Original state restored during cleanup.', flush=True)
