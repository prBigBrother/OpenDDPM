#!/usr/bin/env python3
"""Summarize completed camera/DDC experiments without accessing any device."""
import argparse
import collections
import json
from pathlib import Path


def summarize(folder):
    experiment = json.loads((folder / 'experiment.json').read_text())
    frames = json.loads((folder / 'camera/frames.json').read_text())
    events = json.loads((folder / 'camera/events.json').read_text())
    start, end = experiment['phaseStartUnix'], experiment['phaseEndUnix']
    before, after = experiment['before'], experiment['after']
    requests = experiment['requests']
    return {
        'session': folder.name,
        'mode': experiment['mode'],
        'activePhaseSeconds': end - start,
        'requests': len(requests),
        'outcomes': dict(collections.Counter(
            'ok' if r['reply'].get('ok') else r['reply'].get('error', 'unknown')
            for r in requests)),
        'transportDelta': {k: after['results'][k] - v
                           for k, v in before['results'].items()},
        'invalidVcpReplyDelta': after['invalidVcpReplies'] - before['invalidVcpReplies'],
        'cameraCoversPhase': bool(frames and frames[0]['sourceWallUnix'] <= start
                                 and frames[-1]['sourceWallUnix'] >= end),
        'postObservationSeconds': frames[-1]['sourceWallUnix'] - end if frames else None,
        'lossCandidates': [{
            'visualReview': e.get('visualReview', 'pending'),
            'startUnix': e['start']['sourceWallUnix'],
            'phaseOffsetSeconds': e['start']['sourceWallUnix'] - start,
            'recoveryUnix': e.get('recovered', {}).get('sourceWallUnix'),
            'durationSeconds': (e['recovered']['sourceWallUnix'] - e['start']['sourceWallUnix'])
                               if 'recovered' in e else None,
        } for e in events],
        's3WindowsSaved': len(list((folder / 'ddc').glob('capture-*.bin'))),
        'finalPauseConfirmed': experiment.get('final', {}).get('paused', False),
        'limitations': 'Candidates require visual review. Camera delivery timestamps are not exposure times; S3 windows contain gaps.',
    }


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('session', type=Path)
    args = parser.parse_args()
    result = summarize(args.session)
    (args.session / 'summary.json').write_text(json.dumps(result, indent=2) + '\n')
    print(json.dumps(result, indent=2))
