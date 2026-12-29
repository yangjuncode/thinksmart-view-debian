# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 Andrea Mattera
"""Tests of the boot picture: image/tools/make-splash.py (needs Pillow, skipped without it) and
image/rootfs/usr/local/sbin/thinksmart-splash on a file that stands for the partition.

    python3 -m unittest discover -s image/tests -v
"""

import importlib.machinery
import importlib.util
import os
import struct
import subprocess
import sys
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
TOOL = os.path.join(ROOT, "image/tools/make-splash.py")
SCRIPT = os.path.join(ROOT, "image/rootfs/usr/local/sbin/thinksmart-splash")
SHARE = os.path.join(ROOT, "image/rootfs/usr/local/share/thinksmart-splash")
NEUTRAL = os.path.join(SHARE, "debian.splash")
SOURCE = os.path.join(ROOT, "image/splash/debian.png")
PART_SIZE = 11534336
OFFSET = 4096

sys.dont_write_bytecode = True
try:
    from PIL import Image

    _loader = importlib.machinery.SourceFileLoader("make_splash", TOOL)
    _spec = importlib.util.spec_from_loader("make_splash", _loader)
    make_splash = importlib.util.module_from_spec(_spec)
    _loader.exec_module(make_splash)
except ImportError:
    Image = None


def payload(width=800, height=1280, kind=1, body=b"\x80\x00\x00\x00"):
    blocks = -(-len(body) // 512)
    return (b"SPLASH!!" + struct.pack("<4I", width, height, kind, blocks)).ljust(512, b"\0") + body.ljust(
        blocks * 512, b"\0"
    )


@unittest.skipIf(Image is None, "Pillow is not installed")
class MakeSplash(unittest.TestCase):
    def test_a_picture_comes_back_pixel_for_pixel(self):
        image = Image.new("RGB", (800, 1280), (1, 2, 3))
        for x in range(800):  # a row of different pixels, a row of pairs, a run longer than 128
            image.putpixel((x, 5), (x % 256, (x * 7) % 256, 9))
            image.putpixel((x, 6), (x // 2 % 256, 0, 0))
        blob = make_splash.encode(image)
        self.assertEqual(blob[:8], b"SPLASH!!")
        self.assertEqual(struct.unpack("<4I", blob[8:24])[:3], (800, 1280, 1))
        self.assertEqual(len(blob), 512 + struct.unpack("<I", blob[20:24])[0] * 512)
        self.assertEqual(make_splash.decode(blob).tobytes(), image.tobytes())

    def test_a_copy_of_the_partition_is_read_too(self):
        image = Image.new("RGB", (800, 1280), (10, 20, 30))
        part = bytes(OFFSET) + make_splash.encode(image)
        self.assertEqual(make_splash.decode(part).tobytes(), image.tobytes())

    def test_another_size_is_refused(self):
        with self.assertRaises(ValueError):
            make_splash.encode(Image.new("RGB", (1280, 720)))

    def test_the_neutral_picture_is_the_packed_source(self):
        with open(NEUTRAL, "rb") as f:
            shipped = f.read()
        source = Image.open(SOURCE).convert("RGB")
        self.assertEqual(source.size, (1280, 800))
        self.assertEqual(shipped, make_splash.encode(source.rotate(90, expand=True)))

    def test_the_command_turns_a_landscape_picture(self):
        with tempfile.TemporaryDirectory() as d:
            src, out, back = (os.path.join(d, n) for n in ("in.png", "out.splash", "back.png"))
            image = Image.new("RGB", (1280, 800), (0, 0, 0))
            image.putpixel((0, 0), (255, 0, 0))
            image.save(src)
            subprocess.run([sys.executable, "-B", TOOL, src, out], check=True, capture_output=True)
            subprocess.run([sys.executable, "-B", TOOL, "--decode", out, back], check=True, capture_output=True)
            self.assertEqual(Image.open(back).convert("RGB").tobytes(), image.tobytes())


class DeviceScript(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)
        self.part = os.path.join(self.dir.name, "part")
        self.keep = os.path.join(self.dir.name, "keep", "original.img")
        table = bytes(range(256)) * 16
        self.original = (table + payload(body=b"\xff\x11\x22\x33" * 300)).ljust(PART_SIZE, b"\0")
        with open(self.part, "wb") as f:
            f.write(self.original)

    def run_script(self, *args):
        env = dict(os.environ, SPLASH_PART=self.part, SPLASH_KEEP=self.keep, SPLASH_SHARE=SHARE)
        return subprocess.run(["sh", SCRIPT, *args], env=env, capture_output=True, text=True)

    def read_part(self):
        with open(self.part, "rb") as f:
            return f.read()

    def test_write_keeps_the_original_and_the_first_4096_bytes(self):
        r = self.run_script("write", "debian")
        self.assertEqual(r.returncode, 0, r.stderr)
        now = self.read_part()
        with open(NEUTRAL, "rb") as f:
            neutral = f.read()
        self.assertEqual(len(now), PART_SIZE)
        self.assertEqual(now[:OFFSET], self.original[:OFFSET])
        self.assertEqual(now[OFFSET : OFFSET + len(neutral)], neutral)
        with open(self.keep, "rb") as f:
            self.assertEqual(f.read(), self.original)

    def test_restore_puts_every_byte_back(self):
        self.assertEqual(self.run_script("write", "debian").returncode, 0)
        self.assertEqual(self.run_script("restore").returncode, 0)
        self.assertEqual(self.read_part(), self.original)

    def test_a_second_write_does_not_replace_the_copy_of_the_original(self):
        self.assertEqual(self.run_script("write", "debian").returncode, 0)
        other = os.path.join(self.dir.name, "other.splash")
        with open(other, "wb") as f:
            f.write(payload(body=b"\x80\x01\x02\x03"))
        self.assertEqual(self.run_script("write", other).returncode, 0)
        with open(self.keep, "rb") as f:
            self.assertEqual(f.read(), self.original)

    def test_wrong_files_are_refused_and_nothing_is_written(self):
        cases = {
            "not a picture": bytes(600),
            "another size": payload(width=1280, height=800),
            "not packed": payload(kind=0),
            "shorter than its header says": payload(body=b"\x80\x00\x00\x00" * 200)[:-512],
            "larger than the partition": payload(body=bytes(PART_SIZE)),
        }
        for name, blob in cases.items():
            with self.subTest(name):
                bad = os.path.join(self.dir.name, "bad.splash")
                with open(bad, "wb") as f:
                    f.write(blob)
                r = self.run_script("write", bad)
                self.assertNotEqual(r.returncode, 0)
                self.assertEqual(self.read_part(), self.original)

    def test_restore_without_a_copy_is_refused(self):
        self.assertNotEqual(self.run_script("restore").returncode, 0)
        self.assertEqual(self.read_part(), self.original)

    def test_a_partition_without_a_picture_is_not_kept_as_the_original(self):
        with open(self.part, "wb") as f:
            f.write(bytes(PART_SIZE))
        self.assertNotEqual(self.run_script("write", "debian").returncode, 0)
        self.assertFalse(os.path.exists(self.keep))

    def test_status_says_what_is_there(self):
        r = self.run_script("status")
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn("picture 800x1280", r.stdout)
        self.assertIn("none yet", r.stdout)


if __name__ == "__main__":
    unittest.main()
