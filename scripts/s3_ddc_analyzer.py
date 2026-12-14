#!/usr/bin/env python3
"""Capture from the dedicated S3 only; never resets or flashes either board."""
import argparse
import os
import collections
import json
from pathlib import Path
import time
import termios
from ddc_capture_encoding import unpack_capture

import serial
from serial.tools import list_ports

S3_SERIAL = os.environ.get('OPENDDPM_S3_SERIAL', '').strip().upper()


class AnalyzerSerial(serial.Serial):
    """Native S3 CDC instrument: never issue modem-line reset sequences.

    On this Mac, pyserial's two sequential DTR/RTS ioctls at open reset S3
    even when both desired values were set False before open. Suppress those
    ioctls entirely; baud/flow-control configuration remains standard pyserial.
    This class intentionally cannot be used for esptool/reset operations.
    """
    def _update_dtr_state(self):
        pass

    def _update_rts_state(self):
        pass


def open_analyzer(port_name='/dev/cu.usbmodem1101', timeout=25):
    """Open only the known S3; tolerate its bounded USB re-enumeration.

    Never pulse reset lines. HUPCL is disabled to avoid a close-induced modem
    control transition. Firmware bootNonce/uptime expose any unexpected reboot.
    """
    if not S3_SERIAL:
        raise RuntimeError('Set OPENDDPM_S3_SERIAL to your verified analyzer USB serial')
    deadline = time.monotonic()+timeout
    last_error = None
    while time.monotonic() < deadline:
        devices = list(list_ports.comports())
        requested = next((p for p in devices if p.device == port_name), None)
        if requested and (requested.serial_number or '').upper() != S3_SERIAL:
            raise RuntimeError(f'Refusing non-analyzer port {port_name}')
        device = next((p for p in devices if (p.serial_number or '').upper() == S3_SERIAL), None)
        if not device:
            time.sleep(.3)
            continue
        port = AnalyzerSerial(port=None, baudrate=921600, timeout=.3, write_timeout=2)
        try:
            port.dtr=False; port.rts=False; port.port=device.device; port.open()
            settings=termios.tcgetattr(port.fileno())
            settings[2] &= ~termios.HUPCL
            termios.tcsetattr(port.fileno(), termios.TCSANOW, settings)
            port.reset_input_buffer()
            port.write(b'info\n')
            info=read_event(port, min(deadline, time.monotonic()+8))
            if info.get('event')!='info' or info.get('device')!='OpenDDPM DDC Analyzer':
                raise RuntimeError('Unexpected analyzer protocol')
            return port, info
        except (serial.SerialException, OSError, TimeoutError) as error:
            last_error=error
            port.close()
            time.sleep(.4)
        except Exception:
            port.close()
            raise
    raise TimeoutError(f'Analyzer did not reconnect: {type(last_error).__name__}')


def read_event(port, deadline):
    while time.monotonic() < deadline:
        line = port.readline()
        try:
            event = json.loads(line)
        except (ValueError, UnicodeDecodeError):
            continue  # ROM boot text is not a protocol frame.
        if isinstance(event, dict):
            if event.get('event') == 'error':
                raise RuntimeError(event)
            return event
    raise TimeoutError('No analyzer response')


def check_test(data, rate):
    # Both captured channels observe the same 100 kHz hardware PWM source.
    if any((b & 1) != ((b >> 1) & 1) for b in data):
        raise RuntimeError('Self-test channels disagree')
    edges = [i for i in range(1, len(data)) if (data[i] ^ data[i-1]) & 1]
    runs = [b-a for a, b in zip(edges, edges[1:])]
    expected = rate / 200000
    if len(runs) < 100 or any(abs(n-expected) > 1 for n in runs):
        raise RuntimeError(f'Unexpected sample continuity: {collections.Counter(runs)}')
    measured = rate * len(runs) / (2 * sum(runs))
    if abs(measured - 100000) > 1000:
        raise RuntimeError(f'Unexpected test frequency: {measured}')
    return {'passed': True, 'measuredHz': measured,
            'halfPeriodSamples': dict(collections.Counter(runs)), 'edges': len(edges)}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('operation', choices=['info', 'capture', 'selftest'])
    parser.add_argument('--port', default='/dev/cu.usbmodem1101')
    parser.add_argument('--samples', type=int, default=1000000)
    parser.add_argument('--rate', type=int, choices=[1000000, 2000000, 5000000], default=2000000)
    parser.add_argument('--trigger', choices=['none', 'sda-falling', 'marker-rising'], default='none')
    parser.add_argument('--output', type=Path)
    parser.add_argument('--rle', action='store_true', help='Lossless transfer compression; analyzer >=0.2.0')
    args = parser.parse_args()
    connection, info = open_analyzer(args.port)
    with connection as port:
        print(json.dumps(info), flush=True)
        if args.operation == 'info':
            return
        trigger = ['none', 'sda-falling', 'marker-rising'].index(args.trigger)
        command = f'{args.operation}{"_rle" if args.rle else ""} {args.samples} {args.rate}'
        if args.operation == 'capture':
            command += f' {trigger}'
        port.write((command+'\n').encode())
        deadline = time.monotonic()+20
        while True:
            event = read_event(port, deadline)
            if event.get('event') == 'armed':
                print('ARMED', flush=True)
            if event.get('event') == 'data':
                break
        count = event['samples']
        if event['channels'] != 8 or not 1024 <= count <= 4000000:
            raise RuntimeError(f'Invalid capture header: {event}')
        transfer_count=event.get('bytes',count)
        if not isinstance(transfer_count,int) or not 0<transfer_count<=count*5:
            raise RuntimeError('Invalid encoded byte count')
        payload = bytearray()
        deadline = time.monotonic()+90
        while len(payload) < transfer_count and time.monotonic() < deadline:
            payload.extend(port.read(min(65536, transfer_count-len(payload))))
        if len(payload)!=transfer_count:
            raise RuntimeError('Incomplete encoded capture')
        data=unpack_capture(payload,event)
        if read_event(port, time.monotonic()+5).get('event') != 'done':
            raise RuntimeError('Missing transfer completion')
    output = args.output or Path('local/s3-ddc-analyzer-2026-11-16/captures')/str(time.time_ns())
    output.parent.mkdir(parents=True, exist_ok=True)
    output.with_suffix('.bin').write_bytes(data)
    metadata = {**event, 'device': info, 'usbSerial': S3_SERIAL,
                'pins': [18, 18] if args.operation == 'selftest' else [8, 9, 10]}
    if args.operation == 'selftest':
        metadata['test'] = check_test(data, event['sampleRate'])
    output.with_suffix('.json').write_text(json.dumps(metadata, indent=2)+'\n')
    print(json.dumps({'file': str(output.with_suffix('.bin')), 'samples': count,
                      'sampleRate': event['sampleRate'], 'test': metadata.get('test')}))


if __name__ == '__main__':
    main()
