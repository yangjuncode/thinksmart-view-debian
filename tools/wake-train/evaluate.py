# SPDX-License-Identifier: GPL-3.0-or-later
import argparse
import hashlib
import json
import math
import os
from pathlib import Path
import statistics
import subprocess
import tempfile
import wave


def load(folder):
    labels = json.loads((folder / 'labels.json').read_text())
    with wave.open(str(folder / 'audio.wav')) as wav:
        if (wav.getframerate(), wav.getnchannels(), wav.getsampwidth()) != (16000, 1, 2):
            raise ValueError('Expected 16 kHz mono S16_LE')
        pcm = wav.readframes(960001)
    if not 0 < len(pcm) <= 1920000 or labels['samples'] * 2 != len(pcm) or labels['rate'] != 16000:
        raise ValueError('Invalid sample count or rate')
    if hashlib.sha256(pcm).hexdigest() != labels['sha256']:
        raise ValueError('PCM checksum mismatch')
    if labels['split'] not in ('train', 'enroll', 'dev', 'test'):
        raise ValueError('Unknown recording split')
    validate(labels)
    return labels, pcm


def validate(labels):
    previous = 0
    for event in labels['events']:
        start, end = event['start'], event['end']
        command = event.get('command_start', labels['samples'])
        if any(type(v) is not int for v in (start, end, command)) or not (
                previous <= start < end <= command <= labels['samples']):
            raise ValueError('Expected ordered, disjoint sample intervals within the recording')
        previous = end


def annotate(args):
    labels, _ = load(args.folder)
    if labels.get('reviewed'):
        raise ValueError('Already annotated')
    if args.background:
        if labels['events']:
            raise ValueError('Existing word in background clip')
    else:
        if labels['events']:
            raise ValueError('Existing labels; refusing to overwrite')
        for spec in args.word:
            values = [int(v) for v in spec.split(':')]
            if len(values) not in (2, 3):
                raise ValueError('Use START:END[:COMMAND_START] in samples')
            labels['events'].append(dict(zip(('start', 'end', 'command_start'), values)))
    validate(labels)
    labels['reviewed'] = True
    with tempfile.NamedTemporaryFile('w', dir=args.folder, delete=False) as out:
        json.dump(labels, out, indent=2)
        out.flush()
        os.fsync(out.fileno())
    os.replace(out.name, args.folder / 'labels.json')


def match(events, hits):
    remaining = set(range(len(hits)))
    pairs = []
    for event in events:
        possible = [i for i in sorted(remaining) if event['start'] <= hits[i]['anchor'] and
                    abs(hits[i]['anchor'] - event['end']) <= 4800]
        if possible:
            index = min(possible, key=lambda i: abs(hits[i]['anchor'] - event['end']))
            remaining.remove(index)
            pairs.append((event, hits[index]))
    return pairs, len(remaining)


def word_report(inputs, matches):
    report = dict(lost=0, recovered=0, clips=[])
    for labels, _ in inputs:
        key = labels['sha256']
        words = []
        for event in labels['events']:
            start, end = event['start'], event['end']
            continuous = matches['continuous'][key].get(start)
            off = matches['off'][key].get(start)
            delta = None
            if continuous is None:
                outcome = 'missed' if off is None else 'recovered'
            elif off is None:
                outcome = 'lost'
            else:
                outcome = 'matched'
                delta = (off - continuous) / 16
            if outcome in ('lost', 'recovered'):
                report[outcome] += 1
            words.append(dict(start=start, end=end, continuous=continuous, off=off, delta_ms=delta, outcome=outcome))
        report['clips'].append(dict(sha256=key, words=words))
    return report


def summary(rows, anchors=None):
    pairs, false_hits, count, samples, forwarded = [], 0, 0, 0, 0
    for labels, output in rows:
        matched, extra = match(labels['events'], output['hits'])
        if anchors is not None:
            anchors[labels['sha256']] = {e['start']: h['anchor'] for e, h in matched}
        pairs.extend(matched)
        false_hits += extra
        samples += labels['samples']
        count += len(labels['events'])
        forwarded += output['forwarded']
    segments = [(e, h) for e, h in pairs if h['reason'] == 'ok']
    outside = sum(h['speaker_start'] < e['start'] or h['speaker_end'] > e['end'] for e, h in segments)
    unmatched_segments = sum(hit['reason'] == 'ok' for _, output in rows for hit in output['hits']) - len(segments)
    stats = dict(words=count, matched=len(pairs), missed=count - len(pairs), false_hits=false_hits,
                 unmatched_segments=unmatched_segments, false_hits_per_hour=false_hits * 57600000 / samples,
                 recall=len(pairs) / count if count else None,
                 seconds=samples / 16000, forwarded_seconds=forwarded / 16000,
                 rejected=len(pairs) - len(segments), segments=len(segments), outside=outside,
                 outside_rate=outside / len(segments) if segments else None,
                 rejection_rate=1 - len(segments) / len(pairs) if pairs else None,
                 safe_coverage=(len(segments) - outside) / count if count else None)
    for field in ('start', 'end'):
        errors = [(h[field] - e[field]) / 16 for e, h in segments]
        if errors:
            stats[field + '_median_ms'] = statistics.median(errors)
            stats[field + '_abs_p95_ms'] = sorted(map(abs, errors))[math.ceil(.95 * len(errors)) - 1]
    commands = [max(0, h['end'] - e['command_start']) for e, h in segments if 'command_start' in e]
    stats['speaker_command_overlap'] = sum(h['speaker_end'] > e['command_start'] for e, h in segments
                                           if 'command_start' in e)
    stats['commands_with_segment'] = len(commands)
    stats['commands_overlapped'] = sum(v > 0 for v in commands)
    stats['max_command_overlap_ms'] = max(commands) / 16 if commands else None
    return stats


def run(args):
    files = {p.name: hashlib.sha256(p.read_bytes()).hexdigest() for p in
             (args.models / 'kws.param', args.models / 'kws.bin')}
    config = dict(models=files, threshold_percent=args.threshold, confirm_ms=args.confirm,
                  dedup_ms=args.dedup, keyword='xiaohong', anchor='first_threshold_frame_end')
    inputs = [load(folder) for folder in args.folders]
    sessions = {s['session'] for s, _ in inputs}
    checksums = {s['sha256'] for s, _ in inputs}
    if len(checksums) != len(inputs):
        raise ValueError('Duplicate input')
    for labels, _ in inputs:
        if not labels.get('reviewed') or labels['split'] != ('dev' if args.action == 'calibrate' else 'test'):
            raise ValueError('Expected reviewed dev clips for calibration or reviewed test clips for evaluation')
    if args.action == 'evaluate':
        frozen = json.loads(args.calibration.read_text())
        if (frozen['config'] != config or sessions.intersection(frozen['sessions']) or
                checksums.intersection(frozen['checksums'])):
            raise ValueError('Changed configuration or calibration data leakage')
    else:
        frozen = dict(config=config, sessions=sorted(sessions), checksums=sorted(checksums), offsets_ms={})
    report = getattr(args, 'word_report', None)
    matches = {'continuous': {}, 'off': {}} if report else {}
    for mode in ('continuous', 'off'):
        offset = frozen['offsets_ms'].get(mode, 0) if args.action == 'calibrate' else frozen['offsets_ms'][mode]
        rows = []
        for labels, pcm in inputs:
            cmd = [args.replay, args.models, mode, str(offset), str(args.threshold), str(args.confirm), str(args.dedup)]
            result = json.loads(subprocess.check_output(cmd, input=pcm, timeout=90))
            if result['samples'] != labels['samples']:
                raise ValueError('Truncated replay')
            rows.append((labels, result))
        if args.action == 'calibrate':
            delays = [(h['anchor'] - e['end']) / 16 for s, r in rows for e, h in match(s['events'], r['hits'])[0]]
            if not delays or not -120 <= statistics.median(delays) <= 300:
                raise ValueError('No usable calibration for ' + mode)
            frozen['offsets_ms'][mode] = round(statistics.median(delays))
            print(json.dumps(dict(mode=mode, matched=len(delays), offset_ms=frozen['offsets_ms'][mode])))
        else:
            print(json.dumps(dict(mode=mode, offset_ms=offset, **summary(rows, matches.get(mode)))))
    if report:
        with report.open('x') as out:
            json.dump(dict(config=config, offsets_ms=frozen['offsets_ms'], **word_report(inputs, matches)), out, indent=2)
    if args.action == 'calibrate':
        with args.calibration.open('x') as out:
            json.dump(frozen, out, indent=2)


def main():
    os.umask(0o077)
    parser = argparse.ArgumentParser()
    actions = parser.add_subparsers(dest='action', required=True)
    mark = actions.add_parser('annotate')
    mark.add_argument('folder', type=Path)
    choice = mark.add_mutually_exclusive_group(required=True)
    choice.add_argument('--background', action='store_true')
    choice.add_argument('--word', action='append', metavar='START:END[:COMMAND_START]', help='16 kHz sample indices')
    for action in ('calibrate', 'evaluate'):
        cmd = actions.add_parser(action)
        if action == 'evaluate':
            cmd.add_argument('--word-report', type=Path, metavar='FILE',
                             help='Write per-word JSON with 16 kHz sample positions and off minus continuous delay in ms')
        cmd.add_argument('models', type=Path)
        cmd.add_argument('calibration', type=Path)
        cmd.add_argument('folders', type=Path, nargs='+')
        cmd.add_argument('--replay', type=Path, default=Path(__file__).resolve().parents[2] / 'build/wake/replay')
        cmd.add_argument('--threshold', type=int, default=65)
        cmd.add_argument('--confirm', type=int, default=40)
        cmd.add_argument('--dedup', type=int, default=2000)
    args = parser.parse_args()
    try:
        (annotate if args.action == 'annotate' else run)(args)
    except (OSError, ValueError, KeyError, subprocess.SubprocessError, wave.Error) as exc:
        parser.error(str(exc))


if __name__ == '__main__':
    main()
