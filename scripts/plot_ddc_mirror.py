#!/usr/bin/env python3
"""Plot measured SDA, shared SCL and the isolated C3 SCL-output mirror.

Pass time ranges in microseconds from capture start. The optional reference
time is an extrapolated poll time, not a measured independent PS5 output.
"""
import argparse
import json
from pathlib import Path

import matplotlib
matplotlib.use('Agg')
import matplotlib.pyplot as plt
import numpy as np


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('capture', type=Path)
    p.add_argument('--window', action='append', nargs=2, type=float, required=True)
    p.add_argument('--reference-us', type=float)
    p.add_argument('--output', type=Path, required=True)
    args = p.parse_args()
    meta = json.loads(args.capture.with_suffix('.json').read_text())
    rate = meta['sampleRate']
    raw = np.frombuffer(args.capture.read_bytes(), dtype=np.uint8)
    fig, axes = plt.subplots(len(args.window), 1, squeeze=False,
                             figsize=(13, 2.9 * len(args.window)))
    for ax, (start, end) in zip(axes[:, 0], args.window):
        begin = max(0, int(start * rate / 1e6))
        stop = min(len(raw), int(end * rate / 1e6))
        if begin >= stop:
            raise ValueError('Window outside capture')
        t = np.arange(begin, stop) / rate * 1e6
        for bit, base, color in [(2, 2.6, '#b05b13'), (1, 1.3, '#1671bd'),
                                 (0, 0, '#188456')]:
            ax.step(t, ((raw[begin:stop] >> bit) & 1) * .7 + base,
                    where='post', color=color, linewidth=1.3)
        if args.reference_us is not None and start < args.reference_us < end:
            ax.axvline(args.reference_us, color='#be3340', linestyle='--')
        ax.set(xlim=(start, end), ylim=(-.2, 3.6),
               yticks=[.35, 1.65, 2.95],
               yticklabels=['SDA шины', 'SCL шины', 'SCL C3 / GPIO6'],
               xlabel='Время от начала записи, мкс')
        ax.ticklabel_format(axis='x', style='plain', useOffset=False)
        ax.grid(axis='x', alpha=.2)
    fig.suptitle('Конфликт DDC: собственные такты C3 и общая шина\n'
                 f'{args.capture.stem}, захват {rate / 1e6:g} МГц; ' +
                 ('пунктир — ожидаемое время запроса PS5' if args.reference_us is not None else 'измеренные цифровые уровни'), fontsize=13)
    fig.tight_layout(rect=(0, 0, 1, .92))
    args.output.parent.mkdir(parents=True, exist_ok=True)
    fig.savefig(args.output, dpi=160)


if __name__ == '__main__':
    main()
