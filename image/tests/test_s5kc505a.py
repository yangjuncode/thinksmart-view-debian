# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 Andrea Mattera
"""Tests of the front camera's driver (driver/s5kc505a/s5kc505a.c) without a kernel or a sensor: its controls, format
and streaming functions, compiled with fake-v4l2.c, which stands for both (needs a C compiler, skipped without it)."""

import collections
import errno
import os
import shutil
import subprocess
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
DRIVER = os.path.join(ROOT, "driver/s5kc505a/s5kc505a.c")
KERNEL = os.path.join(ROOT, "image/tests/fake-v4l2.c")

# What a step returned, the picture the driver declares, the one the sensor sends ("" when it is stopped)
Step = collections.namedtuple("Step", "ret declared sent")


@unittest.skipIf(shutil.which("cc") is None, "no C compiler")
class Camera(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(tmp.cleanup)
        with open(DRIVER) as f:
            text = f.read()
        begin, end = text.index("#define S5KC505A_LINK_FREQ"), text.index("static int s5kc505a_enum_mbus_code(")
        with open(os.path.join(tmp.name, "driver.h"), "w") as f:
            f.write(text[begin:end])
        cls.program = os.path.join(tmp.name, "camera")
        subprocess.run(["cc", "-w", "-I", tmp.name, "-o", cls.program, KERNEL], check=True)

    def camera(self, *steps):
        out = subprocess.run([self.program, *steps], check=True, capture_output=True, text=True).stdout
        lines = [Step(int(ret), declared, sent) for ret, declared, sent in (x.split(",") for x in out.splitlines())]
        self.assertEqual(len(lines), len(steps))
        return lines

    def test_every_size_and_flip_comes_out_as_declared(self):
        for size, exposure in ("2608x1960", 2000), ("1936x1096", 1100), ("1304x980", 2000), ("1296x736", 780):
            for h, v in (0, 0), (1, 0), (0, 1), (1, 1):
                with self.subTest(size=size, h=h, v=v):
                    steps = self.camera(size, f"hflip={h}", f"vflip={v}",
                                        "start", "stop", "start", "stop", "wait", "start")
                    self.assertEqual({s.ret for s in steps}, {0})
                    self.assertEqual(steps[-1].declared, f"{size} order {v * 2 + h} exposure {exposure}")
                    for s in steps[3], steps[5], steps[8]:
                        self.assertEqual(s.sent, s.declared)
                    self.assertEqual(steps[7].sent, "")

    def test_starts_again_after_a_stop_that_failed(self):
        for pause in [], ["wait"]:
            steps = self.camera("start", "stop!", *pause, "start")
            self.assertEqual(steps[-1].ret, 0)
            self.assertEqual(steps[-1].sent, steps[-1].declared)

    def test_starts_again_after_a_start_that_failed(self):
        for before in [], ["start", "stop"]:  # the supplies fail, or the sensor has its power and the bus fails
            steps = self.camera(*before, "start!", "start")
            self.assertLess(steps[-2].ret, 0)
            self.assertEqual(steps[-1].ret, 0)
            self.assertEqual(steps[-1].sent, steps[-1].declared)

    def test_a_format_refused_while_streaming_leaves_the_old_one(self):
        steps = self.camera("start", "1304x980", "2608x1960", "stop", "start", "stop", "1304x980", "start")
        self.assertEqual(steps[1], Step(-errno.EBUSY, *steps[0][1:]))
        self.assertEqual(steps[2], steps[0])  # the size it already has
        self.assertEqual(steps[4], steps[0])
        self.assertEqual(steps[7], Step(0, *["1304x980 order 0 exposure 2000"] * 2))

    def test_the_flips_do_not_move_while_streaming(self):
        steps = self.camera("start", "hflip=1", "vflip=1")
        self.assertEqual(steps[1:], [Step(-errno.EBUSY, *steps[0][1:])] * 2)

    def test_settings_after_a_stop_do_not_need_the_sensor(self):
        # The sensor keeps its power for a second, but what is set then goes to it at the next start
        for setting, picture in (("hflip=1!", "2608x1960 order 1 exposure 2000"),
                                 ("1296x736!", "1296x736 order 0 exposure 780")):
            steps = self.camera("start", "stop", setting, "start")
            self.assertEqual((steps[2].ret, steps[2].declared), (0, picture))
            self.assertEqual(steps[3], Step(0, picture, picture))


if __name__ == "__main__":
    unittest.main()
