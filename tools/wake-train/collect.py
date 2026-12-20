# SPDX-License-Identifier: GPL-3.0-or-later
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import secrets
import subprocess
import threading
import time
import wave


SOURCE = 'thinksmart.aec.source'
ROOT = Path(__file__).resolve().parents[2]
ENV = 'export XDG_RUNTIME_DIR=/run/user/0; '


def check_status(status, active):
    keys = ['Healthy', 'EnhancementEnabled', 'AecEnabled']
    if active:
        keys.extend(['CaptureActive', 'EnhancementActive'])
    if not all(status.get(key) is True for key in keys):
        raise ValueError('Audio1 is not ready')


def check_graph(graph, name):
    def node(target):
        ids = [obj['id'] for obj in graph if obj['type'] == 'PipeWire:Interface:Node' and
               obj['info']['props'].get('node.name') == target]
        if len(ids) != 1:
            raise ValueError('Missing or ambiguous node')
        return ids[0]
    source, stream = node(SOURCE), node(name)
    links = [obj['info'] for obj in graph if obj['type'] == 'PipeWire:Interface:Link' and
             obj['info']['input-node-id'] == stream]
    if not links or any(link['output-node-id'] != source or link['state'] != 'active' for link in links):
        raise ValueError('Enhanced input link is not exclusively active')


def record(args):
    if not args.consent or not 2 <= args.seconds <= 60:
        raise ValueError('Explicit --consent and 2..60 seconds required')
    if not re.fullmatch(r'[A-Za-z0-9][A-Za-z0-9.-]*', args.host):
        raise ValueError('Expected a hostname or IPv4 address')
    for value in (args.speaker, args.scene, args.session):
        if not re.fullmatch(r'[A-Za-z0-9_-]{1,64}', value):
            raise ValueError('Use anonymous IDs')
    folder = args.folder.resolve()
    if ROOT in (folder, *folder.parents) or folder.exists() or args.folder.is_symlink():
        raise ValueError('Choose a new private directory outside the repository')
    ssh = ['ssh', '-T', '-o', 'BatchMode=yes', '-o', 'ConnectTimeout=5', 'root@' + args.host]
    name = 'wake-collect-' + secrets.token_hex(8)

    def query(command):
        return json.loads(subprocess.check_output([*ssh, ENV + command], timeout=6))

    def verify():
        check_status(query('thinksmart-audioctl status --json'), True)
        check_graph(query('pw-dump'), name)

    check_status(query('thinksmart-audioctl status --json'), False)
    cmd = (f'exec timeout -k 1s -s INT {args.seconds + 12}s pw-record --raw --target {SOURCE} '
           f'--rate 16000 --channels 1 --format s16 -P \'{{ node.name = "{name}" '
           'node.dont-fallback = true node.dont-move = true }\' -')
    pcm = bytearray()
    size = args.seconds * 32000
    ready, finished, disconnected = threading.Event(), threading.Event(), threading.Event()
    with subprocess.Popen([*ssh, ENV + cmd], stdout=subprocess.PIPE, stdin=subprocess.DEVNULL) as proc:
        def drain():
            while True:
                data = proc.stdout.read(640)
                if len(data) != 640:
                    disconnected.set()
                    return
                if ready.is_set() and len(pcm) < size:
                    pcm.extend(data)
                    if len(pcm) == size:
                        finished.set()
        thread = threading.Thread(target=drain, daemon=True)
        thread.start()
        try:
            time.sleep(.7)
            verify()
            print('Recording from enhanced input now', flush=True)
            deadline = time.monotonic() + args.seconds + 3
            ready.set()
            while not finished.wait(1):
                if disconnected.is_set() or time.monotonic() > deadline:
                    raise ValueError('Short or interrupted capture')
                verify()
            verify()
            if disconnected.is_set() or proc.poll() is not None or len(pcm) != size:
                raise ValueError('Interrupted capture')
        finally:
            proc.terminate()
            try:
                proc.wait(timeout=2)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait()
            thread.join()
    folder.mkdir(mode=0o700)
    with (folder / 'audio.wav').open('xb') as file, wave.open(file, 'wb') as wav:
        wav.setparams((1, 2, 16000, 0, 'NONE', 'not compressed'))
        wav.writeframes(pcm)
    labels = dict(session=args.session, speaker=args.speaker, scene=args.scene, split=args.split,
                  samples=len(pcm) // 2, rate=16000, sha256=hashlib.sha256(pcm).hexdigest(), events=[])
    with (folder / 'labels.json').open('x') as file:
        json.dump(labels, file, indent=2)


def main():
    os.umask(0o077)
    parser = argparse.ArgumentParser(description='Record an explicitly consented enhanced-source clip on this host')
    parser.add_argument('action', choices=['record'])
    parser.add_argument('host')
    parser.add_argument('folder', type=Path)
    for key in ('session', 'speaker', 'scene'):
        parser.add_argument('--' + key, required=True)
    parser.add_argument('--split', required=True, choices=['train', 'enroll', 'dev', 'test'])
    parser.add_argument('--seconds', type=int, default=5)
    parser.add_argument('--consent', action='store_true', help='All participants consent to saving this recording')
    try:
        record(parser.parse_args())
    except (OSError, ValueError, KeyError, subprocess.SubprocessError) as exc:
        parser.error(str(exc))


if __name__ == '__main__':
    main()
