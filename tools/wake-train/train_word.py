# SPDX-License-Identifier: GPL-3.0-or-later
import argparse
import hashlib
import io
import json
import os
from pathlib import Path
import re
import shlex
import shutil
import struct
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
LAB = ROOT.parent / 'build/wake-lab'

if __name__ == '__main__':
    venv = LAB / 'venv'
    if (venv / 'bin/python').is_file() and Path(sys.prefix) != venv:
        os.execv(venv / 'bin/python', [str(venv / 'bin/python'), *sys.argv])
    os.environ['PATH'] = str(Path(sys.prefix) / 'bin') + os.pathsep + os.environ.get('PATH', '')
    os.environ['OPENBLAS_NUM_THREADS'] = '1'

import numpy as np
import torch

import recipe


def valid_phrase(value):
    if not re.fullmatch('[一-鿿]{4,6}', value) or value == '小红小红':
        raise argparse.ArgumentTypeError('Use 4–6 Chinese characters other than the built-in phrase')
    return value


def synthesize(synth, phrase, speed, pitch):
    raw = subprocess.check_output([*shlex.split(synth), '-v', 'cmn', '-s', str(speed), '-p', str(pitch),
                                   '--stdout', phrase], timeout=30)
    audio = recipe.read_wave(io.BytesIO(raw))
    return np.rint(np.pad(audio, (8000, 16000)) * 24000).clip(-32768, 32767).astype('<i2')


def verify(replay, dest, pcm):
    out = subprocess.check_output([replay, dest, 'off', '0', '65', '40', '2000'], input=pcm.tobytes(), timeout=30)
    result = json.loads(out)
    if result['samples'] != len(pcm):
        raise ValueError('Incomplete ncnn replay')
    return result['hits']


@torch.no_grad()
def export(model, dest):
    model.eval()
    probe = torch.arange(160, dtype=torch.float32).remainder(17).reshape(2, 80).T.contiguous().unsqueeze(0)
    scores, cache = model(probe, model.initial_cache())
    recipe.convert(model, (probe, model.initial_cache()), dest, 'kws')
    if not torch.isfinite(scores).all() or not torch.isfinite(cache).all():
        raise ValueError('Invalid probe output')
    return struct.pack('<fff', *scores.flatten().tolist(), float(cache.double().norm()))


def build(args):
    output = args.output.resolve()
    output.mkdir(mode=0o700, parents=True, exist_ok=True)
    path = output / (args.word + '.tswake')
    if path.exists() or path.is_symlink():
        raise FileExistsError(path)
    replay = ROOT / 'build/wake/replay'
    if not shutil.which('pnnx'):
        raise RuntimeError('Install the pinned pnnx exporter in the training environment')
    subprocess.run(['make', '-C', ROOT / 'wake', '../build/wake/replay'], check=True)
    lock = json.loads(Path(__file__).with_name('m0.lock.json').read_text())
    with tempfile.TemporaryDirectory(dir=output) as tmp:
        work = Path(tmp)
        if (LAB / 'mdtc.py').is_file():
            shutil.copyfile(LAB / 'mdtc.py', work / 'mdtc.py')
        model = recipe.WakeNet(work)
        recipe.train(work, model, args)
        probe = export(model, work)
        weights = (work / 'kws.bin').read_bytes()
        if (recipe.digest(work / 'kws.param') != lock['sha256']['export/kws.param'] or
                len(weights) != 231312 or not np.isfinite(np.frombuffer(weights, '<f4')).all() or
                recipe.digest(work / 'kws.bin') == lock['sha256']['export/kws.bin']):
            raise ValueError('Incompatible model; verify the pinned toolchain and graph')
        passed = 0
        rejected = 0
        fixture = None
        half = args.word[:len(args.word) // 2]
        for speed, pitch in [(185, 42), (205, 50), (230, 56)]:
            pcm = synthesize(args.synth, args.word, speed, pitch)
            hits = verify(replay, work, pcm)
            end = int(np.flatnonzero(np.abs(pcm.astype(np.int32)) > 800)[-1]) + 1
            if len(hits) == 1 and abs(hits[0]['anchor'] - end) <= 4800:
                passed += 1
                if fixture is None:
                    fixture = pcm
            if not verify(replay, work, synthesize(args.synth, half, speed, pitch)):
                rejected += 1
        print(f'Synthetic smoke check: {passed}/3 complete, {rejected}/3 prefixes rejected')
        if passed < 2 or rejected != 3:
            raise ValueError('Insufficient complete hits or prefix triggered; no file published')
        controls = [phrase for phrase in ('去找' + half + '吧', half + '开灯', '小马小马', '小杨小杨',
                                          '小红小红', '今天的天气怎么样', '小麻小麻') if args.word not in phrase]
        for phrase in controls:
            for speed, pitch in ((202, 39), (226, 51), (240, 63)):
                if verify(replay, work, synthesize(args.synth, phrase, speed, pitch)):
                    raise ValueError(f'Unexpected trigger on {phrase}; no file published')
        print(f'Synthetic controls rejected: {len(controls) * 3}')
        if args.fixture:
            with args.fixture.open('xb') as f:
                f.write(fixture.tobytes())
        body = b'TSWK0001' + args.word.encode('utf-8') + probe + weights
        bundle = work / 'package'
        with bundle.open('xb') as out:
            out.write(body + hashlib.sha256(body).digest())
            out.flush()
            os.fsync(out.fileno())
        os.link(bundle, path)
        print(path, hashlib.sha256(bundle.read_bytes()).hexdigest())


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description='Train a single synthetic Mandarin KWS package for local testing')
    parser.add_argument('word', type=valid_phrase)
    parser.add_argument('--output', type=Path, default=ROOT / 'build/wake-packs')
    parser.add_argument('--fixture', type=Path, help='Write a synthetic S16_LE test input outside the package')
    parser.add_argument('--synth', default='espeak-ng' if shutil.which('espeak-ng') else
                        'docker run --rm --network none wake-lab-espeak:trixie')
    parser.set_defaults(count=2048, epochs=18)
    os.umask(0o077)
    torch.set_num_threads(4)
    torch.manual_seed(43)
    try:
        build(parser.parse_args())
    except (ValueError, RuntimeError, OSError, subprocess.SubprocessError) as exc:
        parser.error(str(exc))
