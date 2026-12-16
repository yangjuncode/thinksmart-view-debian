# SPDX-License-Identifier: GPL-3.0-or-later
from pathlib import Path
import runpy
import unittest

watch = runpy.run_path(str(Path(__file__).with_name('panel-watch.py')))
observe = watch['observe']
audit_window = watch['audit_window']


class PanelWatch(unittest.TestCase):
    def test_overlap(self):
        def log(start, end):
            return list(observe((i, 'On' if i % 20 >= 10 else 'Off', i == end)
                                for i in range(start, end + 1, 2)))
        first, second = log(0, 50), log(25, 85)
        result = audit_window(first, second, 15, 75)
        self.assertEqual(result, dict(clean=True, overlap_seconds=25, wakes=3))
        with self.assertRaises(ValueError):
            audit_window(first, log(53, 85), 15, 75)
        with self.assertRaises(ValueError):
            audit_window(first, second, 15, 90)
        second[-1]['gaps'] = 1
        self.assertIsNone(audit_window(first, second, 15, 75)['wakes'])

    def test_shared_state_between_second_log_samples(self):
        def row(uptime, power):
            return dict(uptime=uptime, power=power, wakes=0, gaps=0,
                        seconds=dict(On=0, Off=uptime, unknown=0), final=False)
        first = [row(0, 'Off'), row(17, 'On'), row(30, 'Off')]
        second = [row(10, 'On'), row(20, 'Off'), row(31, 'Off')]
        result = audit_window(first, second, 10, 30)
        self.assertEqual(result, dict(clean=True, overlap_seconds=20, wakes=1))

    def test_short_wake_between_checkpoints(self):
        rows = list(observe((i, 'On' if 100 <= i < 220 else 'Off', i == 900)
                            for i in range(0, 902, 2)))
        self.assertEqual([r['uptime'] for r in rows], [0, 100, 220, 820, 900])
        self.assertEqual(rows[-1]['wakes'], 1)
        self.assertEqual(rows[-1]['seconds'], dict(On=120, Off=780, unknown=0))
        self.assertTrue(rows[-1]['final'])

    def test_missing_data(self):
        rows = list(observe([(0, 'Off', False), (12, 'On', False), (14, 'Off', False),
                             (16, None, False), (18, 'On', True)]))
        self.assertEqual(rows[-1]['wakes'], 0)
        self.assertEqual(rows[-1]['gaps'], 1)
        self.assertEqual(rows[-1]['seconds'], dict(On=2, Off=2, unknown=14))


if __name__ == '__main__':
    unittest.main()
