#!/usr/bin/env python3
"""Keep one USB session open; manually send read-probe commands without reopening/resetting USB."""
import argparse
from pathlib import Path
import select
import re
import sys
import time

import serial


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--port', default='/dev/cu.usbmodem2101')
    parser.add_argument('--log', type=Path, required=True)
    parser.add_argument('--seconds', type=int, default=300)
    args = parser.parse_args()
    port = serial.Serial(port=None, baudrate=115200, timeout=0.1)
    port.dtr = port.rts = False
    port.port = args.port
    port.open()
    started = time.monotonic()
    args.log.parent.mkdir(parents=True, exist_ok=True)
    with args.log.open('w') as log:
        def record(text):
            log.write(text)
            log.flush()
            sys.stdout.write(text)
            sys.stdout.flush()

        record('USB_SESSION_OPEN; no automatic DDC commands. Commands: status, header, identity, read, brightness, rearm, quit\n')
        try:
            while time.monotonic() - started < args.seconds:
                chunk = port.read(8192)
                if chunk:
                    record(chunk.decode('utf-8', errors='replace'))
                if select.select([sys.stdin], [], [], 0)[0]:
                    line = sys.stdin.readline()
                    if not line:
                        break
                    command = line.strip()
                    if command == 'quit':
                        break
                    if command in ('status', 'header', 'identity', 'read', 'brightness', 'rearm') or re.fullmatch(r'set (?:100|[0-9]{1,2})', command):
                        record(f'\nHOST_COMMAND elapsed_s={time.monotonic()-started:.3f} {command}\n')
                        port.write((command + '\n').encode('ascii'))
                        port.flush()
                    else:
                        record('Rejected host command. Allowed: status, header, identity, read, brightness, rearm, quit\n')
        finally:
            port.close()
            record('USB_SESSION_CLOSED\n')


if __name__ == '__main__':
    main()
