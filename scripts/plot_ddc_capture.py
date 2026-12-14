#!/usr/bin/env python3
"""Plot recorded traffic and clock changes; requires matplotlib and numpy.

The dashed line extrapolates the preceding HDCP poll cadence. It is not a
separately measured PS5 output. No driver attribution is made by this plot.
"""
import argparse
import json
import statistics
from pathlib import Path

import matplotlib
matplotlib.use('Agg')
import matplotlib.pyplot as plt
import numpy as np

from ddc_decode_capture import decode


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('captures', nargs='+', type=Path)
    parser.add_argument('--output', required=True, type=Path)
    args = parser.parse_args()
    fig, axes = plt.subplots(2, len(args.captures), squeeze=False,
                             figsize=(7 * len(args.captures), 6.5))
    for col, path in enumerate(args.captures):
        meta = json.loads(path.with_suffix('.json').read_text())
        rate = meta['sampleRate']
        raw = path.read_bytes()
        decoded = decode(raw, rate)
        frames = decoded['frames']
        bad = next(f for f in frames if f.get('address') == 0x37
                   and f.get('read') and len(f['bytes']) != 12)
        polls = [f['start'] for f in frames if f.get('address') == 0x3a
                 and not f.get('read')]
        preceding = [p for p in polls if p < bad['start']]
        # Use the last five complete intervals, including the final poll.
        last = preceding[-6:]
        predicted = last[-1] + statistics.median(b-a for a, b in zip(last, last[1:]))
        ax = axes[0, col]
        ax.eventplot(np.array(polls) / rate * 1000, lineoffsets=1,
                     linelengths=.45, colors='#1671bd')
        for f in frames:
            if f.get('address') == 0x37:
                ax.broken_barh([(f['start'] / rate * 1000,
                                (f['end']-f['start']) / rate * 1000)],
                              (-.2, .4), facecolors='#d87717')
        ax.axvline(bad['start'] / rate * 1000, color='#be3340', alpha=.6)
        ax.set(yticks=[0, 1], yticklabels=['DDC/CI C3', 'HDCP PS5'],
               xlim=(0, len(raw) / rate * 1000), ylim=(-.6, 1.6),
               xlabel='Время от начала записи, мс', title=path.stem)
        ax.grid(axis='x', alpha=.2)
        ax = axes[1, col]
        begin = max(0, int(predicted - rate * .000080))
        end = min(len(raw), int(predicted + rate * .000120))
        samples = np.frombuffer(raw, dtype=np.uint8)[begin:end]
        t = (np.arange(begin, end)-predicted) / rate * 1e6
        ax.step(t, ((samples >> 1) & 1) * .7 + 1.3,
                where='post', color='#1671bd', label='SCL')
        ax.step(t, (samples & 1) * .7, where='post', color='#188456', label='SDA')
        ax.axvline(0, color='#be3340', linestyle='--', label='Ожидаемый запрос PS5')
        ax.set(yticks=[.35, 1.65], yticklabels=['SDA', 'SCL'], ylim=(-.2, 2.3),
               xlim=(-80, 120), xlabel='Относительно ожидаемого запроса PS5, мкс',
               title='Фрагмент внутри чтения C3 — шина уже занята')
        ax.grid(axis='x', alpha=.2)
        ax.legend(loc='upper center', bbox_to_anchor=(.5, -.26), ncol=2, fontsize=9)
    fig.suptitle('DDC: две записи нарушения обмена, частота захвата 5 МГц', fontsize=16)
    fig.tight_layout(rect=(0, .04, 1, .94))
    args.output.parent.mkdir(parents=True, exist_ok=True)
    fig.savefig(args.output, dpi=160)


if __name__ == '__main__':
    main()
