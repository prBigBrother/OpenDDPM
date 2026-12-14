#!/usr/bin/env python3
"""Decode S3 byte-per-sample captures: bit 0 SDA, bit 1 SCL.

Raw records are kept alongside the decoded JSON. Simultaneous sampled changes
are flagged; this decoder cannot measure analog rise time or assign bus drivers.
"""
import argparse
import collections
import json
from pathlib import Path


def decode(data, rate):
    frames = []
    frame = None
    previous = data[0] & 3 if data else 3
    last_scl = 0
    widths = {0: collections.Counter(), 1: collections.Counter()}
    simultaneous = []
    start_count = stop_count = 0

    def finish(at, reason):
        nonlocal frame
        if frame is None:
            return
        bits = frame.pop('bits')
        records = []
        for pos in range(0, len(bits)-8, 9):
            value = 0
            for bit in bits[pos:pos+8]:
                value = value*2 + bit[1]
            records.append({'value': value, 'ack': bits[pos+8][1] == 0,
                            'at': bits[pos][0], 'ackAt': bits[pos+8][0]})
        frame.update(end=at, endReason=reason, bytes=records,
                     trailingBits=[b[1] for b in bits[len(records)*9:]])
        if records:
            frame.update(address=records[0]['value'] >> 1,
                         read=bool(records[0]['value'] & 1))
        frames.append(frame)
        frame = None

    for index, byte in enumerate(data):
        current = byte & 3
        if current == previous:
            continue
        changed = current ^ previous
        if changed == 3:
            simultaneous.append(index)
        old_scl, scl = bool(previous & 2), bool(current & 2)
        if old_scl != scl:
            widths[int(old_scl)][index-last_scl] += 1
            last_scl = index
        if old_scl and scl and changed & 1:
            if not current & 1:
                start_count += 1
                repeated = frame is not None
                finish(index, 'repeated_start')
                frame = {'start': index, 'repeated': repeated, 'bits': []}
            else:
                stop_count += 1
                finish(index, 'stop')
        elif not old_scl and scl and frame is not None:
            frame['bits'].append((index, current & 1))
        previous = current
    finish(len(data), 'capture_end')
    return {'samples': len(data), 'sampleRate': rate, 'starts': start_count,
            'stops': stop_count, 'simultaneousEdges': simultaneous,
            'sclLowWidthsSamples': dict(widths[0]),
            'sclHighWidthsSamples': dict(widths[1]), 'frames': frames}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('capture', type=Path)
    args = parser.parse_args()
    metadata = json.loads(args.capture.with_suffix('.json').read_text())
    result = decode(args.capture.read_bytes(), metadata['sampleRate'])
    args.capture.with_suffix('.decoded.json').write_text(json.dumps(result, indent=2)+'\n')
    print(json.dumps({k:v for k,v in result.items() if k not in
                      ['frames','sclLowWidthsSamples','sclHighWidthsSamples','simultaneousEdges']}))
    print('simultaneous sampled edges:', len(result['simultaneousEdges']))
    print('SCL low widths (us, count):', [(int(n)*1e6/result['sampleRate'], c) for n,c in
          sorted(result['sclLowWidthsSamples'].items(),key=lambda x:-x[1])[:12]])
    print('SCL high widths (us, count):', [(int(n)*1e6/result['sampleRate'], c) for n,c in
          sorted(result['sclHighWidthsSamples'].items(),key=lambda x:-x[1])[:12]])
    for f in result['frames'][:80]:
        values=f['bytes'];address=f.get('address')
        payload=' '.join(f"{b['value']:02x}{'' if b['ack'] else '!'}" for b in values[:20])
        print(f"{f['start']*1e3/result['sampleRate']:.3f}..{f['end']*1e3/result['sampleRate']:.3f} ms",
              f"addr={address:#04x}" if address is not None else 'no address',
              'R' if f.get('read') else 'W', 'bytes', len(values), f['endReason'],
              'trailing',f['trailingBits'], payload)


if __name__ == '__main__':
    main()
