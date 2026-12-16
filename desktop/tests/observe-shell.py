#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""One passive measurement or an audit of a week of mobile desktop measurements."""
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
import time

WEEK = 7 * 86400
MAX_GAP = 20 * 60


def run(*args):
    return subprocess.check_output(args, text=True, timeout=5).strip()


def sample():
    os.environ.setdefault('XDG_RUNTIME_DIR', '/run/user/0')
    row = dict(epoch=int(time.time()), uptime=int(time.clock_gettime(time.CLOCK_BOOTTIME)),
               boot=Path('/proc/sys/kernel/random/boot_id').read_text().strip(), ok=False)
    try:
        for name in ('shell', 'screen', 'labwc'):
            scope = ['--user'] if name == 'shell' else []
            props = run('systemctl', *scope, 'show', 'thinksmart-' + name,
                        '-p', 'ActiveState,MainPID,InvocationID,NRestarts')
            state = dict(line.split('=', 1) for line in props.splitlines())
            row[name] = state['InvocationID']
            row[name + '_restarts'] = int(state['NRestarts'])
            if not row[name] or state['ActiveState'] != 'active' or int(state['MainPID']) <= 0:
                raise ValueError(name)
            if name == 'shell':
                pid = state['MainPID']
        proc = Path('/proc') / pid
        row['sha256'] = hashlib.sha256((proc / 'exe').read_bytes()).hexdigest()
        mem = (proc / 'smaps_rollup').read_text().splitlines()
        for key in ('Rss', 'Pss'):
            row[key] = int(next(x for x in mem if x.startswith(key + ':')).split()[1])
        row['dpms'] = next(Path('/sys/class/drm').glob('card*-DSI-1/dpms')).read_text().strip()
        row['rescue'] = run('systemctl', '--user', 'show', 'thinksmart-rescue', '-p', 'ActiveState', '--value')
        for service in ('org.thinksmart.Shell', 'org.freedesktop.Notifications'):
            owner = run('busctl', '--user', '--timeout=3', 'call', 'org.freedesktop.DBus',
                        '/org/freedesktop/DBus', 'org.freedesktop.DBus', 'GetConnectionUnixProcessID', 's', service)
            if owner != 'u ' + pid:
                raise ValueError(service)
        run('busctl', '--user', '--auto-start=no', '--timeout=3', 'call', 'org.thinksmart.Shell',
            '/org/thinksmart/Shell', 'org.freedesktop.DBus.Peer', 'Ping')
        row['ok'] = row['rescue'] == 'inactive' and row['dpms'] in ('On', 'Off')
    except (OSError, ValueError, KeyError, StopIteration, subprocess.SubprocessError) as error:
        row['error'] = type(error).__name__
    return row


def audit(rows):
    start = previous = None
    breaks = 0
    keys = ('boot', 'sha256', 'shell', 'screen', 'labwc', 'shell_restarts', 'screen_restarts', 'labwc_restarts')
    for row in rows:
        if not row['ok']:
            start = previous = None
            breaks += 1
            continue
        if previous and (not 0 <= row['uptime'] - previous['uptime'] <= MAX_GAP or
                         any(row[k] != previous[k] for k in keys)):
            start = None
            breaks += 1
        if start is None:
            start = row
        previous = row
    span = previous['uptime'] - start['uptime'] if previous else 0
    return dict(samples=len(rows), interruptions=breaks, continuous_seconds=span,
                remaining_seconds=max(0, WEEK - span), week_observed=span >= WEEK)


if __name__ == '__main__':
    if len(sys.argv) == 1:
        print(json.dumps(sample(), separators=(',', ':')))
    else:
        with open(sys.argv[1]) as log:
            print(json.dumps(audit([json.loads(line) for line in log])))
