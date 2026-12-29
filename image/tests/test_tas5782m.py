# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 Andrea Mattera
"""The speaker driver when the I2C bus fails, without a device: tas5782m-bench.c runs the real driver on a chip made of
an array. And its installer, when a program opens the sound card in the middle.

    python3 -m unittest discover -s image/tests

The driver needs a C compiler: without one its tests are skipped."""

import os
import pathlib
import re
import shutil
import signal
import subprocess
import tempfile
import unittest

HERE = pathlib.Path(__file__).resolve().parent
DRIVER = HERE.parent.parent / "driver/tas5782m"
CC = os.environ.get("CC") or shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")


def firmware():
    """Register and value pairs in the order of the Lenovo firmware, which is not ours to publish."""
    def page(book, number):
        return [(0x00, 0), (0x7f, book), (0x00, number)]
    pairs = [(0x00, 0), (0x7f, 0), (0x02, 0x80), (0x00, 0), (0x7f, 0), (0x22, 3), (0x00, 0), (0x7f, 0), (0x02, 0)]
    for number in range(0x1b, 0x20):
        pairs += page(0x8c, number) + [(reg, (number * 7 + reg) & 0xff) for reg in range(0x40, 0x50)]
    pairs += page(0x8c, 0x23) + [(0x14, 0), (0x15, 0), (0x16, 0), (0x17, 1)]
    pairs += page(0, 0) + [(0x07, 0), (0x08, 0x20), (0x55, 7)] + page(0, 0) + [(0x3d, 0x30), (0x3e, 0x30)]
    pairs += page(0, 1) + [(0x02, 0), (0x00, 0), (0x7f, 0), (0x03, 0), (0x2a, 0x11)]
    return bytes(b for pair in pairs for b in pair)


@unittest.skipUnless(CC, "no C compiler")
class Driver(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        folder = tempfile.TemporaryDirectory()
        cls.addClassCleanup(folder.cleanup)
        cls.folder = pathlib.Path(folder.name)
        # the headers of the kernel are empty files: what the driver needs of them is in the bench
        for source in DRIVER.glob("*.[ch]"):
            for name in re.findall(r"#include <((?:linux|sound)/[\w/]+\.h)>", source.read_text()):
                (cls.folder / name).parent.mkdir(exist_ok=True)
                (cls.folder / name).touch()
        (cls.folder / "firmware.bin").write_bytes(firmware())
        subprocess.run([CC, "-std=gnu11", "-g", "-O1", "-Wall", "-fsanitize=address,undefined",
                        "-fno-sanitize-recover=undefined", "-I", cls.folder, "-I", DRIVER,
                        HERE / "tas5782m-bench.c", "-o", cls.folder / "bench"], check=True)

    def bench(self, name, volume_mode=0):
        done = subprocess.run([self.folder / "bench", self.folder / "firmware.bin", name, str(volume_mode)],
                              text=True, capture_output=True, timeout=60)
        self.assertEqual(done.returncode, 0, done.stdout + done.stderr[-3000:])

    def test_no_errors(self):
        self.bench("no_errors")

    def test_one_error(self):
        self.bench("one_error")
        self.bench("one_error", volume_mode=1)

    def test_lost_write(self):
        self.bench("lost_write")
        self.bench("lost_write", volume_mode=1)

    def test_bus_away_for_a_moment(self):
        self.bench("away")

    def test_write_always_refused(self):
        self.bench("refused")

    def test_never_louder_than_asked_nor_silent_for_good(self):
        self.bench("volume")

    def test_bus_stuck(self):
        self.bench("stuck")

    def test_one_timeout(self):
        self.bench("timeout")

    def test_chip_never_answers(self):
        self.bench("dead")

    def test_removed_while_a_program_plays(self):
        self.bench("remove")

    def test_no_sleep_in_the_middle(self):
        self.bench("sleep")


@unittest.skipUnless(os.path.isdir("/proc/self/fd"), "no /proc")
class Installer(unittest.TestCase):
    """install-module.sh in a folder that stands in for the device, with commands that do nothing."""

    COMMANDS = {
        "modinfo": 'case "$2" in vermagic) echo "7.1.3-msm8953 SMP preempt" ;; parm) echo "volume_mode:int" ;; esac',
        "depmod": '[ ! -e "$ROOT/busy" ] || { sleep 60 3< "$ROOT/dev/snd/pcmC0D0p" > /dev/null 2>&1 &\n'
                  'echo $! > "$ROOT/busy"; }',
        "dmesg": "echo tas5782m",
        "modprobe": "", "systemctl": "", "amixer": "",
    }

    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = pathlib.Path(folder.name)
        script = (DRIVER / "install-module.sh").read_text()
        for path in "/usr/lib/modules", "/var/lib/thinksmart", "/sys/bus/i2c", "/dev/snd", "/proc/asound/cards":
            self.assertIn(path, script)
            script = script.replace(path, f"{self.root}{path}")
        self.write("install-module.sh", script)
        for name, body in self.COMMANDS.items():
            self.write(f"bin/{name}", f"#!/bin/sh\n{body}\n").chmod(0o755)
        self.module = self.write("usr/lib/modules/7.1.3-msm8953/extra/snd-soc-tas5782m.ko", "old")
        self.write("proc/asound/cards", "0 [cd18781y ]")
        self.write("sys/bus/i2c/drivers/tas5782m/1-0049", "")
        self.unbind = self.write("sys/bus/i2c/drivers/tas5782m/unbind", "")
        self.card = self.write("dev/snd/pcmC0D0p", "")

    def write(self, name, text):
        path = self.root / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text)
        return path

    def install(self):
        env = dict(os.environ, ROOT=self.root, PATH=f"{self.root}/bin:{os.environ['PATH']}")
        return subprocess.run(["bash", self.root / "install-module.sh", self.write("new.ko", "new")], env=env,
                              text=True, capture_output=True, timeout=30)

    def test_installs(self):
        done = self.install()
        self.assertEqual(done.returncode, 0, done.stderr)
        self.assertEqual((self.module.read_text(), self.unbind.read_text()), ("new", "1-0049\n"))

    def test_card_open(self):
        with open(self.card):
            done = self.install()
        self.assertEqual(done.returncode, 1, done.stderr)
        self.assertEqual((self.module.read_text(), self.unbind.read_text()), ("old", ""))

    def test_card_opened_in_the_middle(self):
        busy = self.write("busy", "")
        done = self.install()
        os.kill(int(busy.read_text()), signal.SIGKILL)
        self.assertEqual(done.returncode, 1, done.stderr)
        self.assertEqual((self.module.read_text(), self.unbind.read_text()), ("new", ""))
        self.assertIn("installed but not loaded", done.stderr)


if __name__ == "__main__":
    unittest.main()
