# SPDX-License-Identifier: GPL-3.0-or-later
import runpy
from pathlib import Path
import unittest

observer = runpy.run_path(str(Path(__file__).with_name('observe-shell.py')))
audit = observer['audit']
week = observer['WEEK']


class Observation(unittest.TestCase):
    def setUp(self):
        row = dict(ok=True, boot='a', shell='b', screen='c', labwc='d', sha256='e',
                   shell_restarts=0, screen_restarts=0, labwc_restarts=0)
        self.rows = [dict(row, uptime=i) for i in range(0, week + 1, 600)]

    def test_duration(self):
        self.assertFalse(audit([])['week_observed'])
        self.assertFalse(audit(self.rows[:-1])['week_observed'])
        self.assertTrue(audit(self.rows)['week_observed'])

    def test_gap(self):
        self.assertFalse(audit(self.rows[:1] + self.rows[4:])['week_observed'])

    def test_changes(self):
        for key in self.rows[0]:
            with self.subTest(key=key):
                changed = self.rows.copy()
                changed[500] = dict(changed[500], **{key: False if key == 'ok' else 0 if key == 'uptime' else 'other'})
                self.assertFalse(audit(changed)['week_observed'])


if __name__ == '__main__':
    unittest.main()
