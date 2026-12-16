#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Temporary DSI power observation. Emit transitions and ten-minute checkpoints."""
import argparse
import json
from pathlib import Path
import time


def observe(samples):
    previous = state = checkpoint = None
    totals = dict(On=0, Off=0, unknown=0)
    wakes = gaps = 0
    for now, power, final in samples:
        if power not in ('On', 'Off'):
            power = 'unknown'
        gap = previous is not None and now - previous > 4
        if previous is not None:
            totals['unknown' if gap else state] += now - previous
        gaps += int(gap)
        wakes += int(not gap and state == 'Off' and power == 'On')
        if power != state or gap or final or now - checkpoint >= 600:
            checkpoint = now
            yield dict(uptime=round(now, 2), power=power, wakes=wakes, gaps=gaps,
                       seconds={k: round(v, 2) for k, v in totals.items()}, final=final)
        previous, state = now, power


def audit_window(first, second, start, end):
    """Check two overlapping logs from the same boot. Count transitions once."""
    if not first or not second or not start < end:
        raise ValueError('expected two logs and an increasing time window')
    for rows in (first, second):
        if any(b['uptime'] <= a['uptime'] for a, b in zip(rows, rows[1:])):
            raise ValueError('non-increasing panel timestamps')
    overlap = first[-1]['uptime'] - second[0]['uptime']
    if not first[0]['uptime'] <= start <= second[0]['uptime'] <= first[-1]['uptime'] <= end <= second[-1]['uptime']:
        raise ValueError('logs do not cover the requested window with overlap')
    # Try transition times from both logs. A shared state can begin at a
    # timestamp found only in the first log.
    cut = None
    for candidate in sorted({r['uptime'] for r in first + second
                             if second[0]['uptime'] <= r['uptime'] <= first[-1]['uptime']}):
        left = [r for r in first if r['uptime'] <= candidate]
        right = [r for r in second if r['uptime'] <= candidate]
        if left[-1]['power'] == right[-1]['power'] and left[-1]['power'] in ('On', 'Off'):
            cut = candidate
            break
    if cut is None:
        raise ValueError('no common panel state')
    rows = left + [r for r in second if r['uptime'] > cut]
    changes = [(a, b) for a, b in zip(rows, rows[1:]) if start < b['uptime'] <= end]
    clean = all(not r['gaps'] and not r['seconds']['unknown'] and r['power'] in ('On', 'Off')
                for r in first + second)
    wakes = sum(a['power'] == 'Off' and b['power'] == 'On' for a, b in changes)
    return dict(overlap_seconds=round(overlap, 2), clean=clean, wakes=wakes if clean else None)


def samples(panel, seconds):
    end = time.monotonic() + seconds
    while True:
        try:
            power = panel.read_text().strip()
        except OSError:
            power = 'unknown'
        now = time.monotonic()
        yield now, power, now >= end
        if now >= end:
            return
        time.sleep(min(2, end - now))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--audit', nargs=4, metavar=('FIRST', 'SECOND', 'START', 'END'),
                        help='check overlapping JSONL logs using monotonic seconds')
    parser.add_argument('--seconds', type=int, default=7 * 86400,
                        help='monitoring duration in seconds (default 7 days)')
    args = parser.parse_args()
    if args.audit:
        first, second, start, end = args.audit
        def load(path):
            return [json.loads(line) for line in Path(path).read_text().splitlines()]
        result = audit_window(load(first), load(second), float(start), float(end))
        print(json.dumps(result))
        raise SystemExit(0 if result['clean'] else 1)
    if args.seconds < 1:
        parser.error('duration must be positive')
    panel, = Path('/sys/class/drm').glob('card*-DSI-1/dpms')
    for record in observe(samples(panel, args.seconds)):
        record['epoch'] = int(time.time())
        print(json.dumps(record), flush=True)
