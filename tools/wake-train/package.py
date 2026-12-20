# SPDX-License-Identifier: GPL-3.0-or-later
import argparse
import hashlib
import json
import os
from pathlib import Path
import tempfile


CONV2D_SHA256 = '08c8a57616d696364c48930c23d6b287151119e3042504ee466ebb9fe1c28c15'


def campplus_conv2d(raw):
    magic, header, *rows = raw.decode('ascii').splitlines()
    layers, blobs = map(int, header.split())
    if magic != '7767517' or len(rows) != layers:
        raise ValueError('Invalid CAM++ graph header')
    out = []
    for row in rows:
        fields = row.split()
        if fields[0] != 'Convolution1D':
            out.append(row)
            continue
        _, name, ni, no, src, dst, *params = fields
        p = dict(tuple(map(int, pair.split('='))) for pair in params)
        if ni != '1' or no != '1' or not set(p) <= {0, 1, 2, 3, 4, 5, 6, 9}:
            raise ValueError('Unsupported CAM++ convolution')
        oc = p[0]
        ic, rem = divmod(p[6], oc * p[1])
        if rem or ic <= 0:
            raise ValueError('Invalid CAM++ channel count')
        out += [f'Reshape pre_{name} 1 1 {src} pre_{dst} 0=-1 1=1 2={ic}',
                f'Convolution {name} 1 1 pre_{dst} post_{dst} ' + ' '.join(params) + ' 11=1 12=1 13=1 14=0 16=0',
                f'Reshape post_{name} 1 1 post_{dst} {dst} 0=-1 1={oc}']
    return ('\n'.join([magic, f'{len(out)} {blobs + len(out) - layers}', *out]) + '\n').encode('ascii')


def manifest(lock, calibration=None, speaker=False):
    files = {name: lock['sha256']['export/' + name] for name in ('kws.param', 'kws.bin')}
    decoder = lock['kws'].copy()
    if calibration is not None:
        expected = dict(models=files.copy(), threshold_percent=round(decoder['threshold'] * 100),
                        confirm_ms=decoder['confirm_ms'], dedup_ms=decoder['dedup_ms'],
                        keyword=decoder['keyword'], anchor=decoder['anchor'])
        if calibration['config'] != expected:
            raise ValueError('Calibration does not match the exported model and decoder')
        offset = calibration['offsets_ms']['off']
        if type(offset) is not int or not -120 <= offset <= 300:
            raise ValueError('Invalid calibration offset')
        decoder['anchor_offset_ms'] = offset
    if speaker:
        if calibration is None:
            raise ValueError('Speaker identification requires calibrated keyword boundaries')
        for name in ('campplus.param', 'campplus.bin'):
            files[name] = lock['sha256']['export/' + name]
    checks = {'kws_scores': [7.709212513873354e-05, 0.0003911257372237742],
              'kws_cache_norm': 68.8221664428711}
    if speaker:
        checks.update(speaker_first=[-2.2219464778900146, -3.392641067504883, 0.37289711833000183, -1.0104923248291016],
                      speaker_norm=28.484403610229492)
    return dict(format=1, stage=lock['stage'], frontend=lock['frontend'], keywords=[decoder['keyword']],
                kws=dict(decoder, output_stride_ms=10), speaker=lock['speaker'] if speaker else None,
                vad='off', sha256=files, self_test=checks)


def build(source, root, calibration=None, speaker=False, *, conv2d=False):
    lock = json.loads(Path(__file__).with_name('m0.lock.json').read_text())
    info = manifest(lock, calibration, speaker)
    if conv2d:
        if not speaker:
            raise ValueError('CAM++ conversion requires --speaker')
        info['sha256']['campplus.param'] = CONV2D_SHA256
    encoded = json.dumps(info, sort_keys=True, separators=(',', ':'), allow_nan=False).encode('utf-8') + b'\n'
    version = 'v1-' + hashlib.sha256(encoded).hexdigest()
    root.mkdir(mode=0o755, parents=True, exist_ok=True)
    final = root / version
    if final.exists() or final.is_symlink():
        raise FileExistsError(final)
    with tempfile.TemporaryDirectory(dir=root) as staging:
        staging = Path(staging)
        for name, expected in info['sha256'].items():
            raw = (source / name).read_bytes()
            if conv2d and name == 'campplus.param':
                if hashlib.sha256(raw).hexdigest() != lock['sha256']['export/' + name]:
                    raise ValueError('Checksum mismatch: original CAM++ graph')
                raw = campplus_conv2d(raw)
            if hashlib.sha256(raw).hexdigest() != expected:
                raise ValueError('Checksum mismatch: ' + name)
            (staging / name).write_bytes(raw)
        (staging / 'manifest.json').write_bytes(encoded)
        for path in staging.iterdir():
            path.chmod(0o644)
            with path.open('rb') as stream:
                os.fsync(stream.fileno())
        staging.chmod(0o755)
        sync_directory(staging)
        staging.rename(final)
    sync_directory(root)
    return final


def sync_directory(path):
    fd = os.open(path, os.O_RDONLY | os.O_DIRECTORY)
    try:
        os.fsync(fd)
    finally:
        os.close(fd)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description='Stage a versioned experimental package without activating it')
    parser.add_argument('source', type=Path)
    parser.add_argument('root', type=Path)
    parser.add_argument('--calibration', type=Path)
    parser.add_argument('--speaker', action='store_true')
    parser.add_argument('--conv2d', action='store_true', help='Convert CAM++ to the pinned 1xK graph for ARMv8-A')
    args = parser.parse_args()
    try:
        calibration = json.loads(args.calibration.read_text()) if args.calibration else None
        print(build(args.source, args.root, calibration, args.speaker, conv2d=args.conv2d))
    except (OSError, KeyError, TypeError, ValueError) as error:
        parser.error(str(error))
