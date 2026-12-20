# SPDX-License-Identifier: GPL-3.0-or-later
import argparse
import hashlib
import json
import os
from pathlib import Path
import tempfile
import threading
import unittest
from unittest.mock import patch
import wave

import collect
import evaluate


class FakeStream:
    def __init__(self, short=False):
        self.ready = threading.Event()
        self.stopped = threading.Event()
        self.stdout = self
        self.remaining = 5 if short else 100
        self.short = short

    def read(self, size):
        self.ready.wait(3)
        if self.remaining:
            self.remaining -= 1
            return bytes(size)
        if not self.short:
            self.stopped.wait(3)
        return b''

    def poll(self):
        return None

    def terminate(self):
        self.stopped.set()
        self.ready.set()

    def wait(self, timeout=None):
        return 0

    def __enter__(self):
        return self

    def __exit__(self, *args):
        self.terminate()


class TestCollection(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.addCleanup(os.umask, os.umask(0o077))
        self.folder = Path(tmp.name) / 'clip'
        self.args = argparse.Namespace(folder=self.folder, host='example.invalid', session='s1', speaker='s',
                                       scene='quiet', split='dev', seconds=2, consent=True)
        self.graph = [{'type': 'PipeWire:Interface:Node', 'id': i, 'info': {'props': {'node.name': name}}}
                      for i, name in enumerate([collect.SOURCE, 'wake-collect-fixed'])]
        self.graph.append({'type': 'PipeWire:Interface:Link', 'info': {
            'input-node-id': 1, 'output-node-id': 0, 'state': 'active'}})
        self.status = {k: True for k in ('Healthy', 'EnhancementEnabled', 'AecEnabled', 'CaptureActive', 'EnhancementActive')}

    def record(self, short=False, drop=False):
        proc = FakeStream(short)
        checks = 0

        def query(cmd, timeout):
            nonlocal checks
            if cmd[-1].endswith('pw-dump'):
                checks += 1
                if drop and checks > 1:
                    return '[]'
                return json.dumps(self.graph)
            return json.dumps(self.status)

        def start(*args, **kwargs):
            threading.Timer(.05, proc.ready.set).start()

        with patch('collect.secrets.token_hex', return_value='fixed'), patch('collect.time.sleep'), \
                patch('collect.subprocess.check_output', side_effect=query), \
                patch('collect.subprocess.Popen', return_value=proc) as launch, patch('builtins.print', side_effect=start):
            collect.record(self.args)
            cmd = launch.call_args.args[0][-1]
            self.assertIn('--target thinksmart.aec.source', cmd)
            self.assertIn('node.dont-fallback = true', cmd)
            self.assertIn('node.dont-move = true', cmd)

    def test_no_consent(self):
        self.args.consent = False
        with patch('collect.subprocess.check_output') as query, self.assertRaises(ValueError):
            collect.record(self.args)
        query.assert_not_called()

    def test_wrong_link(self):
        self.graph[-1]['info']['output-node-id'] = 99
        with self.assertRaises(ValueError):
            self.record()
        self.assertFalse(self.folder.exists())

    def test_not_active(self):
        self.status['CaptureActive'] = False
        with self.assertRaises(ValueError):
            self.record()
        self.assertFalse(self.folder.exists())

    def test_disconnected(self):
        with self.assertRaises(ValueError):
            self.record(drop=True)
        self.assertFalse(self.folder.exists())

    def test_short(self):
        with self.assertRaises(ValueError):
            self.record(short=True)
        self.assertFalse(self.folder.exists())

    def test_record_and_annotate(self):
        self.record()
        with wave.open(str(self.folder / 'audio.wav')) as clip:
            self.assertEqual(clip.getnframes(), 32000)
        self.assertEqual(self.folder.stat().st_mode & 0o777, 0o700)
        for path in self.folder.iterdir():
            self.assertEqual(path.stat().st_mode & 0o777, 0o600)
        labels, _ = evaluate.load(self.folder)
        self.assertEqual(labels['sha256'], hashlib.sha256(bytes(64000)).hexdigest())
        args = argparse.Namespace(folder=self.folder, word=['1600:16000:16100'], background=False)
        evaluate.annotate(args)
        labels, _ = evaluate.load(self.folder)
        self.assertTrue(labels['reviewed'])
        self.assertEqual(labels['events'], [dict(start=1600, end=16000, command_start=16100)])
        with self.assertRaises(ValueError):
            evaluate.annotate(args)

    def test_word_report(self):
        self.record()
        labels, _ = evaluate.load(self.folder)
        labels.update(split='test', reviewed=True, events=[dict(start=0, end=14000), dict(start=16000, end=30000)])
        (self.folder / 'labels.json').write_text(json.dumps(labels))
        models = {}
        for name in ('kws.bin', 'kws.param'):
            (self.folder / name).write_bytes(name.encode())
            models[name] = hashlib.sha256(name.encode()).hexdigest()
        config = dict(models=models, threshold_percent=65, confirm_ms=40, dedup_ms=2000,
                      keyword='xiaohong', anchor='first_threshold_frame_end')
        calibration = self.folder / 'calibration.json'
        calibration.write_text(json.dumps(dict(config=config, sessions=['dev'], checksums=[],
                                               offsets_ms=dict(continuous=15, off=15))))
        report = self.folder / 'words.json'
        argv = ['evaluate.py', 'evaluate', str(self.folder), str(calibration), str(self.folder)]

        def replay(cmd, input, timeout):
            anchor = 14000 if cmd[2] == 'continuous' else 30000
            return json.dumps(dict(samples=32000, forwarded=32000, hits=[dict(anchor=anchor, reason='uncertain_bounds')]))

        with patch('evaluate.subprocess.check_output', side_effect=replay) as launch, \
                patch('sys.argv', argv + ['--word-report', str(report)]), patch('builtins.print') as output:
            evaluate.main()
            self.assertEqual(launch.call_count, 2)
            self.assertEqual([json.loads(call.args[0])['matched'] for call in output.call_args_list], [1, 1])
        data = json.loads(report.read_text())
        self.assertEqual((data['lost'], data['recovered']), (1, 1))
        self.assertEqual(data['clips'][0]['sha256'], labels['sha256'])
        self.assertEqual(data['clips'][0]['words'], [
            dict(start=0, end=14000, continuous=14000, off=None, delta_ms=None, outcome='lost'),
            dict(start=16000, end=30000, continuous=None, off=30000, delta_ms=None, outcome='recovered')])
        self.assertEqual(report.stat().st_mode & 0o777, 0o600)

    def test_metrics(self):
        labels = dict(samples=48000, events=[dict(start=1600, end=16000, command_start=16000),
                                            dict(start=20000, end=36000)])
        result = dict(forwarded=32000, hits=[dict(anchor=16000, reason='ok', start=1600, end=16160,
                                                  speaker_start=1920, speaker_end=16080),
                                            dict(anchor=17000, reason='ok', start=1700, end=16000),
                                            dict(anchor=36000, reason='uncertain_bounds')])
        values = evaluate.summary([(labels, result)])
        self.assertEqual(values['matched'], 2)
        self.assertEqual(values['false_hits'], 1)
        self.assertEqual(values['outside'], 1)
        self.assertEqual(values['rejected'], 1)
        self.assertEqual(values['end_abs_p95_ms'], 10)
        self.assertEqual(values['max_command_overlap_ms'], 10)
        self.assertEqual(values['safe_coverage'], 0)
        self.assertEqual(values['speaker_command_overlap'], 1)
        self.assertEqual(values['unmatched_segments'], 1)
        result['hits'][0]['speaker_end'] = 15200
        self.assertEqual(evaluate.summary([(labels, result)])['safe_coverage'], .5)


if __name__ == '__main__':
    unittest.main()
