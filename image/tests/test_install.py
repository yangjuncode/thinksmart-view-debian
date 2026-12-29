# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 Andrea Mattera
"""image/tools/install.py against a file that stands for the eMMC (fake-edl.py)."""
import contextlib
import gzip
import importlib.util
import io
import os
import random
import re
import shutil
import stat
import struct
import subprocess
import sys
import tempfile
import time
import unittest
from unittest import mock

HERE = os.path.dirname(os.path.abspath(__file__))
spec = importlib.util.spec_from_file_location("install", os.path.join(HERE, "..", "tools", "install.py"))
inst = importlib.util.module_from_spec(spec)
spec.loader.exec_module(inst)
S = inst.SECTOR
inst.usb_seen = lambda: None          # the stand-in for edl is not on USB: the installer just tries to read
ROOM = mock.patch.object(inst.shutil, "disk_usage", return_value=mock.Mock(free=99 << 30))    # whatever this one has


def stock_table(persist=5238784, sectors=65536):
    """Lenovo's table as far as the installer looks: system short, the old persist after it."""
    t = bytearray(inst.blob(inst.GPT_MAIN, inst.GPT_MAIN_SHA))
    e = 2 * S + 23 * 128                                             # entry 24, system
    struct.pack_into("<Q", t, e + 40, inst.SYSTEM_START + inst.STOCK_SYSTEM_SECTORS - 1)
    e = 2 * S + 26 * 128                                             # entry 27, persist
    struct.pack_into("<QQ", t, e + 32, persist, persist + sectors - 1)
    return bytes(t)


class Tables(unittest.TestCase):
    def test_our_table(self):
        main = inst.blob(inst.GPT_MAIN, inst.GPT_MAIN_SHA)
        tail = inst.blob(inst.GPT_BACKUP, inst.GPT_BACKUP_SHA)
        total, parts = inst.parse_gpt(main)
        self.assertEqual(total, inst.TOTAL)
        self.assertEqual(parts[24], ("system", inst.SYSTEM_START, inst.SYSTEM_SECTORS))
        self.assertEqual(parts[27], ("persist", 15204319, 65536))
        self.assertEqual(parts[21], ("boot", 790528, 65536))
        self.assertEqual(tail[-S:][:8], b"EFI PART")                # entries, then the header in the last sector
        self.assertEqual(len(tail) // S, 14)
        self.assertEqual(inst.classify(main)[0], "installed")

    def test_stock_and_strangers(self):
        self.assertEqual(inst.classify(stock_table())[0], "stock")
        t = bytearray(stock_table())
        struct.pack_into("<Q", t, 2 * S + 20 * 128 + 32, 800000)     # boot somewhere else
        with self.assertRaises(inst.Stop):
            inst.classify(bytes(t))
        t = bytearray(stock_table())
        struct.pack_into("<Q", t, S + 32, 30000000)                  # a larger eMMC
        with self.assertRaises(inst.Stop):
            inst.classify(bytes(t))
        with self.assertRaises(inst.Stop):
            inst.classify(bytes(34 * S))


class Flow(unittest.TestCase):
    def setUp(self):
        ROOM.start()
        self.addCleanup(ROOM.stop)
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        d = self.tmp.name
        self.emmc = os.path.join(d, "emmc")
        with open(self.emmc, "wb") as f:                             # sparse: only the tables are there
            f.truncate(inst.TOTAL * S)
            f.write(stock_table())
            f.seek(5238784 * S)
            f.write(b"old persist")
        self.image = os.path.join(d, "system.img")
        with open(self.image, "wb") as f:
            f.write(b"\x11" * 510 + b"\x55\xaa" + b"root" * 1000)
        self.lk2nd = os.path.join(d, "lk2nd.img")
        with open(self.lk2nd, "wb") as f:
            f.write(b"ANDROID!" + b"\x22" * 5000)
        self.splash = os.path.join(d, "x.splash")
        with open(self.splash, "wb") as f:
            f.write(b"SPLASH!!" + b"\x33" * 1016)
        self.backup = os.path.join(d, "backup")
        os.environ["FAKE_EMMC"] = self.emmc
        os.environ.pop("FAKE_FAIL", None)
        self.edl = f"{sys.executable} {os.path.join(HERE, 'fake-edl.py')}"

    def at(self, sector, n):
        with open(self.emmc, "rb") as f:
            f.seek(sector * S)
            return f.read(n)

    def run_install(self, *extra, answers=()):
        answers = iter(answers)
        return inst.main(["--image", self.image, "--lk2nd", self.lk2nd, "--splash", self.splash,
                          "--backup-dir", self.backup, "--edl", self.edl, *extra], ask=lambda _: next(answers))

    def test_dry_run_writes_nothing(self):
        before = self.at(0, 34 * S)
        self.assertEqual(self.run_install("--dry-run"), 0)
        self.assertEqual(self.at(0, 34 * S), before)
        self.assertEqual(self.at(790528, 8), bytes(8))
        self.assertNotIn(" ws ", " " + open(self.emmc + ".log").read().replace("\n", " "))

    def test_an_enter_by_mistake_asks_again(self):
        self.assertEqual(self.run_install("--skip-backup", answers=["", "yess", "no"]), 1)
        self.assertEqual(self.at(790528, 8), bytes(8))
        self.assertEqual(self.run_install("--skip-backup", answers=["", "YES"]), 0)
        self.assertEqual(self.at(790528, 8), b"ANDROID!")

    def test_no_means_no(self):
        self.assertEqual(self.run_install("--skip-backup", answers=["no"]), 1)
        self.assertEqual(self.at(790528, 8), bytes(8))
        with mock.patch.object(inst, "confirm", side_effect=EOFError):          # nobody at a keyboard
            self.assertEqual(self.run_install("--skip-backup"), 130)
        self.assertEqual(self.at(790528, 8), bytes(8))

    def test_stock_to_installed(self):
        # the first two looks at the device fail: the script goes on looking by itself, and says what edl says
        os.environ["FAKE_FAIL"] = "2"
        with contextlib.redirect_stdout(io.StringIO()) as out:
            self.assertEqual(self.run_install("--skip-backup", answers=["yes"]), 0)
        self.assertIn("edl ended with: DeviceClass - USBError(5, 'Input/Output Error')", out.getvalue())
        main = inst.blob(inst.GPT_MAIN, inst.GPT_MAIN_SHA)
        tail = inst.blob(inst.GPT_BACKUP, inst.GPT_BACKUP_SHA)
        self.assertEqual(self.at(0, len(main)), main)
        self.assertEqual(self.at(inst.TOTAL - 14, len(tail)), tail)
        self.assertEqual(self.at(790528, 8), b"ANDROID!")
        self.assertEqual(self.at(inst.SYSTEM_START, 512)[510:], b"\x55\xaa")
        self.assertEqual(self.at(655360 + 8, 8), b"SPLASH!!")
        self.assertEqual(self.at(655360, 8), bytes(8))               # the table in front of the picture is left alone
        self.assertEqual(open(self.emmc + ".log").read().split("\n")[-2], "reset")
        # a second run finds our table and leaves it
        os.environ.pop("FAKE_FAIL")
        open(self.emmc + ".log", "w").close()
        self.assertEqual(self.run_install("--skip-backup", "--yes"), 0)
        self.assertNotIn("ws 0 ", open(self.emmc + ".log").read())

    def test_packed_image(self):
        with open(self.image, "ab") as f:
            f.write(bytes(3 << 20) + b"end")
        with open(self.image, "rb") as f, gzip.open(self.image + ".gz", "wb") as g:
            g.write(f.read())
        os.makedirs(self.backup)
        out = inst.unpacked(self.image + ".gz", self.backup)
        with open(out, "rb") as a, open(self.image, "rb") as b:
            self.assertEqual(a.read(), b.read())

    def test_wrong_files_are_refused_before_writing(self):
        with open(self.lk2nd, "wb") as f:
            f.write(b"not a boot image")
        self.assertEqual(self.run_install("--skip-backup", "--yes"), 1)
        self.assertEqual(self.at(790528, 8), bytes(8))


def read(path):
    with open(path, "rb") as f:
        return f.read()


class Whole(unittest.TestCase):
    """The whole way, with the copy and back, on an eMMC 1024 times smaller: every byte of it is compared."""

    TOTAL = 15269888 // 1024 + 32                                    # so that the new persist and the second table fit
    BOOT, SPLASH, PERSIST, NEW_PERSIST = (n // 1024 for n in (790528, 655360, 5238784, 15204319))

    def setUp(self):
        real = inst.blob
        table = bytearray(real(inst.GPT_MAIN, inst.GPT_MAIN_SHA))
        struct.pack_into("<Q", table, S + 32, self.TOTAL - 1)
        for e in range(2 * S, len(table), 128):
            first, last = struct.unpack_from("<QQ", table, e + 32)
            if last:
                size = max(1, (last - first + 1) // 1024)
                struct.pack_into("<QQ", table, e + 32, first // 1024, first // 1024 + size - 1)
        self.table, self.second = bytes(table), real(inst.GPT_BACKUP, inst.GPT_BACKUP_SHA)
        for patch in (ROOM, mock.patch.multiple(
                inst, TOTAL=self.TOTAL, SYSTEM_START=923648 // 1024, SYSTEM_SECTORS=14280671 // 1024,
                STOCK_SYSTEM_SECTORS=3145728 // 1024, SMALL=64, LOOK=2, PROOF=64,
                blob=lambda text, sha: self.table if text == inst.GPT_MAIN else self.second),
                mock.patch.multiple(inst.Edl, total=self.TOTAL, part=4096)):
            patch.start()
            self.addCleanup(patch.stop)
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.dir, self.folder = tmp.name, os.path.join(tmp.name, "backup")
        some = random.Random("files").randbytes
        self.files = {"image": some(510) + b"\x55\xaa" + some(900 * S) + bytes(900 * S) + some(1234567),
                      "lk2nd": b"ANDROID!" + some(5000), "splash": b"SPLASH!!" + some(4000)}
        self.args = ["--edl", f"{sys.executable} -S {os.path.join(HERE, 'fake-edl.py')}"]
        for what, data in self.files.items():
            self.put(what, data)
            self.args += ["--" + what, os.path.join(self.dir, what)]

    copy = property(lambda self: os.path.join(self.folder, "emmc.bin"))
    whose = property(lambda self: os.path.join(self.folder, "emmc.bin.device"))

    def put(self, name, data):
        with open(os.path.join(self.dir, name), "wb") as f:
            f.write(data)
        return os.path.join(self.dir, name)

    def device(self, name, mounted=1):
        """A ThinkSmart View with Lenovo's Android, which has bytes of its own everywhere."""
        data = bytearray(random.Random(name).randbytes(self.TOTAL * S))
        data[:34 * S] = stock_table(self.PERSIST, 64)
        struct.pack_into("<I", data, self.PERSIST * S + 1024 + 44, mounted)                 # persist is an ext4
        struct.pack_into("<H", data, self.PERSIST * S + 1024 + 56, 0xEF53)
        return self.put(name, data)

    def android_starts(self, device):
        """What every start of Android changes: the times in the superblock of persist."""
        with open(device, "r+b") as f:
            f.seek(self.PERSIST * S + 1024 + 44)
            f.write(struct.pack("<I", 7))

    def installed(self, was):
        """What the device has to hold after the install: what it had, and these."""
        now = bytearray(was)
        for start, data in ((self.BOOT, self.files["lk2nd"]), (self.SPLASH + 8, self.files["splash"]),
                            (inst.SYSTEM_START, self.files["image"]), (self.TOTAL - 14, self.second), (0, self.table),
                            (self.NEW_PERSIST, was[self.PERSIST * S:(self.PERSIST + 64) * S])):
            data = data.ljust(-(-len(data) // S) * S, b"\0")
            now[start * S:start * S + len(data)] = data
        return bytes(now)

    def go(self, device, *args, answers=("yes",), edl_mode=True, **env):
        """The script with this device connected -> (exit code, what it said). It asks as often as it is answered."""
        for name in ["log", "calls", "FAKE_REFUSE", "FAKE_SHORT", "FAKE_WRONG"] + ["loader"] * edl_mode:
            if os.path.exists(f"{device}.{name}"):
                os.remove(f"{device}.{name}")
        left, out = list(answers), io.StringIO()
        with mock.patch.dict(os.environ, FAKE_EMMC=device, **env), contextlib.redirect_stdout(out):
            code = inst.main([*self.args, "--backup-dir", self.folder, *args], ask=lambda q: left.pop(0))
        self.assertEqual(left, [], out.getvalue())
        self.commands = read(device + ".log").decode().splitlines() if os.path.exists(device + ".log") else []
        return code, out.getvalue()

    def goes(self, *args, **kw):
        code, said = self.go(*args, **kw)
        self.assertEqual(code, 0, said)
        return said

    def stops(self, device, *args, **kw):
        """The script stops, and this device is as it was. -> what it said"""
        was = read(device)
        code, said = self.go(device, *args, **kw)
        self.assertEqual(code, 1, said)
        self.assertEqual(read(device), was)
        return said

    def parts_read(self):
        """Where the parts of the copy begin that were read in the last run (everything else that is read is small)."""
        return [int(c.split()[1]) for c in self.commands if c.startswith("rs ") and int(c.split()[2]) > 64]

    def copied(self, device):
        """The copy is made, and the first write fails: nothing is written yet."""
        self.stops(device, answers=("yes", "q"), FAKE_FAIL="ws ")

    def test_copy_install_and_back(self):
        a = self.device("a")
        was = read(a)
        said = self.goes(a)
        self.assertIn("the whole device is copied", said)
        self.assertIn("Your backup, of " + time.strftime("%d %B").lstrip("0"), said)
        self.assertIn(f"--restore {self.folder}", said)              # the way back, as a line that can be used
        self.assertRegex(read(self.whose), rb"^[0-9a-f]{64}\n$")     # a digest: the number itself is kept nowhere
        self.assertEqual(read(self.copy), was)
        self.assertEqual(read(a), self.installed(was))
        self.goes(a, "--restore", self.folder)
        self.assertEqual(read(a), was)

    def test_a_dry_run_of_restore_writes_nothing(self):
        a = self.device("a")
        self.goes(a)
        before = read(a)
        self.goes(a, "--restore", self.folder, "--dry-run", answers=())
        self.assertFalse([c for c in self.commands if c.startswith("ws")])
        self.assertTrue(read(a) == before)

    def test_a_second_device_gets_a_folder_of_its_own(self):
        a, b = self.device("a"), self.device("b")
        was_a, was_b = read(a), read(b)
        self.goes(a)
        for args in ((), ("--yes",)):
            said = self.stops(b, *args, answers=(), THINKSMART_COMMAND="curl ... | sh -s --")
            self.assertIn("is of another ThinkSmart View", said)
            line = next(x for x in said.splitlines() if "curl ... | sh -s -- " in x)
            self.assertTrue(line.endswith(f" --backup-dir {self.folder}-2"), line)
            self.assertEqual(line.count("--backup-dir"), 1)
        self.assertEqual(read(self.copy), was_a)
        self.goes(b, "--backup-dir", self.folder + "-2")
        self.assertEqual(read(self.folder + "-2/emmc.bin"), was_b)
        self.assertEqual(read(b), self.installed(was_b))             # with its own persist
        self.assertIn("is of another ThinkSmart View", self.stops(b, "--restore", self.folder, answers=()))

    def test_an_unfinished_copy_goes_on_only_with_its_device(self):
        a, b = self.device("a"), self.device("b")
        was = read(a)
        self.stops(a, answers=("yes", "q"), FAKE_FAIL="rs 8192 ")
        self.assertIn("is of another ThinkSmart View", self.stops(b, answers=()))
        self.android_starts(a)                                       # it was used in the meantime: still the same one
        self.assertIn("going on from the parts that are there", self.goes(a, edl_mode=False))
        self.assertEqual(self.parts_read(), [8192, 12288])
        self.assertEqual(read(self.copy), was)

    def test_a_copy_of_another_system_than_the_device_has(self):
        """It is of this device, but what the device has now would be lost."""
        a = self.device("a")
        was = read(a)
        self.stops(a, answers=("yes", "q"), FAKE_FAIL="rs 8192 ")
        self.goes(a, "--skip-backup")
        kept = read(self.copy + ".tmp")
        self.assertIn("is of another system", self.stops(a, answers=()))         # half of Android, and Debian now
        self.assertEqual(read(self.copy + ".tmp"), kept)
        self.folder += "-debian"
        self.goes(a)
        self.put("a", was)
        self.assertIn("is of another system", self.stops(a, answers=()))         # all of Debian, and Android now
        self.goes(a, "--restore", self.folder)                                   # going back to it is another matter

    def test_the_connection_drops(self):
        """It goes on when the device is in EDL mode again. When another one is there instead, it stops."""
        a, b = self.device("a"), self.device("b")
        was_a, was_b = read(a), read(b)

        def ask(question):
            asked.append(question)
            self.assertLess(len(asked), 9, "the same question for ever")
            if "Enter when that is done" not in question:
                return "yes"
            os.environ.update(FAKE_EMMC=then, FAKE_FAIL="0")
            if fresh:                                                # otherwise edl does not say the number by itself
                os.remove(then + ".loader")
            return ""

        self.goes(b, "--dry-run", answers=())                        # b has the loader already
        for at in ("rs 8192 ", "ws 0 "):
            for then, fresh in ((b, False), (b, True), (a, True)):
                asked = []
                with self.subTest(at=at, then=then, fresh=fresh), contextlib.redirect_stdout(io.StringIO()) as out:
                    with mock.patch.dict(os.environ, FAKE_EMMC=a, FAKE_FAIL=at):
                        code = inst.main([*self.args, "--backup-dir", self.folder], ask=ask)
                    self.assertEqual(code, 0 if then == a else 1, out.getvalue())
                    self.assertEqual("another ThinkSmart View than the one" in out.getvalue(), then == b)
                    self.assertEqual(read(b), was_b)
            self.assertEqual(read(a), self.installed(was_a))
            self.put("a", was_a)

    def test_another_device_at_the_last_question(self):
        """Its copy is there, so what comes after the yes is a write."""
        a, b = self.device("a"), self.device("b")
        self.copied(a)
        was = read(b)
        with mock.patch.dict(os.environ, FAKE_EMMC=a), contextlib.redirect_stdout(io.StringIO()) as out:
            code = inst.main([*self.args, "--backup-dir", self.folder],
                             ask=lambda question: os.environ.update(FAKE_EMMC=b) or "yes")
        self.assertEqual(code, 1)
        self.assertIn("another ThinkSmart View than the one", out.getvalue())
        self.assertEqual(read(b), was)

    def test_a_copy_that_does_not_say_whose_it_is(self):
        """Made before the number was kept: persist tells while it can, otherwise the person."""
        a = self.device("a")
        was = read(a)
        self.copied(a)
        os.remove(self.whose)
        self.goes(a, "--yes", answers=())                            # the same persist: nothing to ask
        self.assertEqual(read(a), self.installed(was))
        self.assertTrue(os.path.exists(self.whose))

        os.remove(self.whose)                                        # on an installed device nothing tells
        self.assertIn("Nothing tells whether", self.stops(a, "--yes", answers=()))
        self.assertIn("Nothing tells whether", self.stops(a, "--restore", self.folder, "--yes", answers=()))
        self.assertIn(f"--backup-dir {self.folder}-2", self.stops(a, answers=("no",)))
        self.goes(a, "--dry-run", answers=())
        self.assertFalse(os.path.exists(self.whose))
        self.goes(a, answers=("yes", "yes"))
        self.assertTrue(os.path.exists(self.whose))                  # and it is not asked again
        self.goes(a, "--restore", self.folder)
        self.assertEqual(read(a), was)

        os.remove(self.whose)
        self.android_starts(a)                                       # another persist says nothing: still a question
        self.assertIn("Nothing tells whether", self.stops(a, answers=("no",)))
        self.folder += "-new"
        b = self.device("b", mounted=0)                              # as it left the factory: they may all be the same
        self.copied(b)
        os.remove(self.whose)
        self.assertIn("Nothing tells whether", self.stops(b, answers=("no",)))

    def test_an_edl_that_does_not_say_the_number(self):
        a = self.device("a")
        os.makedirs(self.folder)
        self.put("backup/emmc.bin.device", b"of a copy that was moved away")
        self.goes(a, FAKE_MUTE="1")
        self.assertFalse(os.path.exists(self.whose))                 # nobody knows whose this one is
        self.assertEqual(len([c for c in self.commands if c.startswith("send ")]), 1)
        self.assertIn("Nothing tells whether", self.stops(a, "--yes", answers=(), FAKE_MUTE="1"))

    def test_the_copy_that_is_there_stays_and_that_is_said(self):
        a = self.device("a")
        was = read(a)
        self.goes(a)
        with open(a, "r+b") as f:                                    # as an earlier version left it when interrupted
            f.seek((self.TOTAL - 14) * S)
            f.write(was[-14 * S:])
        said = self.goes(a, edl_mode=False)                          # the number has to be asked: edl was used already
        self.assertEqual(read(a), self.installed(was))
        for true in ("no new copy", "What it has now is not copied", time.strftime("%B %Y")):
            self.assertIn(true, said)
        for untrue in ("the whole device is copied", "is copied to this computer first", "Backup complete"):
            self.assertNotIn(untrue, said)
        self.assertEqual(read(self.copy), was)
        self.assertEqual(read(os.path.join(self.folder, "gpt-before.bin")), was[:34 * S])
        self.assertEqual(self.parts_read(), [])
        self.assertEqual([c for c in self.commands if c.startswith("ws 0 ")], [])

    def test_a_copy_that_went_bad(self):
        a = self.device("a")
        self.copied(a)
        with open(self.copy, "r+b") as f:
            f.seek(9000 * S)
            f.write(b"rot")
        self.assertIn("does not match its checksum", self.stops(a, answers=()))
        self.assertIn("does not match its checksum", self.stops(a, "--restore", self.folder, answers=()))
        os.remove(self.copy + ".sha256")
        self.assertIn("no complete backup", self.stops(a, "--restore", self.folder, answers=()))

    def test_a_copy_cut_short_is_never_covered(self):
        a = self.device("a")
        was = read(a)
        self.copied(a)
        os.truncate(self.copy, 9000 * S)
        said = self.goes(a)
        self.assertIn("kept as emmc.bin.1", said)
        self.assertNotIn("going on from the parts", said)
        self.assertEqual(read(self.copy + ".1"), was[:9000 * S])
        self.assertEqual(read(a), self.installed(was))
        os.truncate(self.copy, 9000 * S)                             # and now the device has nothing of it any more
        self.assertIn("is of another system", self.stops(a, answers=()))
        self.assertEqual(os.path.getsize(self.copy), 9000 * S)

    def test_a_part_is_deleted_only_when_it_is_on_the_disk(self):
        """Otherwise a power cut right after the copy takes it, and the device has been written by then."""
        a, seen, sync, remove = self.device("a"), [], os.fsync, os.remove

        def fsync(fd):
            if stat.S_ISDIR(os.fstat(fd).st_mode):                   # some disks cannot do it for a folder
                raise OSError(22, "Invalid argument")
            seen.append("on disk")
            sync(fd)

        with mock.patch.object(os, "fsync", fsync), \
                mock.patch.object(os, "remove", lambda path: seen.append(os.path.basename(path)) or remove(path)):
            self.goes(a)
        parts = [n for n, what in enumerate(seen) if what.startswith("part-") and what.endswith(".bin")]
        self.assertEqual([seen[n - 1] for n in parts], ["on disk"] * 4)

    def test_a_copy_an_earlier_version_left_half_way(self):
        """Its parts, or as far as they were joined. One of them was cut short."""
        a = self.device("a")
        was = read(a)
        for joined, parts, missing in ((0, (0, 4096), [8192, 12288]), (10000, (8192, 12288), [])):
            with self.subTest(joined):
                self.put("a", was)
                self.folder = os.path.join(self.dir, f"left-{joined}")
                os.makedirs(self.folder)
                if joined:
                    self.put(f"left-{joined}/emmc.bin.tmp", was[:joined * S])
                for start in parts:
                    self.put(f"left-{joined}/part-{start:08d}.bin", was[start * S:(start + 4096) * S])
                for start in missing[:1]:
                    self.put(f"left-{joined}/part-{start:08d}.bin", was[start * S:(start + 999) * S])
                self.goes(a, "--yes", answers=())
                self.assertEqual(self.parts_read(), missing)
                self.assertEqual(read(self.folder + "/emmc.bin"), was)
                left = [name for name in os.listdir(self.folder) if name.startswith("part-") or name.endswith(".tmp")]
                self.assertEqual(left, [])

    def test_a_part_that_was_read_wrong_is_read_again(self):
        """The right length, but a late answer of the device is in it."""
        a = self.device("a")
        was = read(a)
        self.assertIn("reads differently every time", self.stops(a, FAKE_WRONG="4096"))
        self.goes(a, FAKE_WRONG="8192:1", FAKE_SHORT="rs 12288:1", answers=("yes", ""))
        self.assertEqual(read(self.copy), was)

    def test_what_the_device_refused_is_seen_and_the_next_run_goes_on(self):
        """edl ends well also when the device refused a write. And wherever a run stops, the next one finishes."""
        a = self.device("a")
        was = read(a)
        self.copied(a)
        for start in (self.BOOT, self.NEW_PERSIST, self.TOTAL - 14, 0, inst.SYSTEM_START, self.SPLASH + 8):
            with self.subTest(start):
                self.put("a", was)
                code, said = self.go(a, FAKE_REFUSE=str(start))
                self.assertEqual(code, 1, said)
                self.assertIn("NOT finished", said)
                self.assertNotIn("is installed", said)
                self.goes(a)
                self.assertEqual(read(a), self.installed(was))
        self.put("a", was)
        self.goes(a, FAKE_REFUSE=f"{inst.SYSTEM_START}:1")           # refused once: written again, nothing to ask
        self.assertEqual(read(a), self.installed(was))
        self.put("a", was)
        self.assertIn("NOT finished", self.go(a, FAKE_SHORT=f"ws {inst.SYSTEM_START}")[1])
        self.assertIn("NOT finished", self.stops(a, "--restore", self.folder, FAKE_REFUSE="0"))

    def test_an_image_that_is_not_one_or_does_not_fit(self):
        a = self.device("a")
        self.put("image", bytes(5000))
        self.assertIn("is not a disk image", self.stops(a, answers=()))
        self.put("image", bytes(510) + b"\x55\xaa" + bytes(inst.SYSTEM_SECTORS * S))
        self.assertIn("larger than the system partition", self.stops(a, answers=()))

    def test_the_disk_filled_up_during_the_download(self):
        a, free = self.device("a"), iter((99 << 30, 5 << 20))
        with mock.patch.object(inst.shutil, "disk_usage", lambda folder: mock.Mock(free=next(free))):
            self.assertIn("the backup needs", self.stops(a))

    def test_the_ticked_application_is_on_the_device(self):
        a, room = self.device("a"), inst.TICKED_SIZE - len(inst.TICKED_MAGIC)
        self.put("image", self.files["image"] + inst.TICKED_MAGIC + b"\n" * room)
        for args, body in ((("--app", "home-companion"), b"home-companion\n"), ((), b"")):     # and not ticked for ever
            self.goes(a, "--skip-backup", *args)
            here = read(a)[inst.SYSTEM_START * S + len(self.files["image"]):][:inst.TICKED_SIZE]
            self.assertEqual(here, inst.TICKED_MAGIC + body.ljust(room, b"\n"))

    def test_a_new_image_with_the_name_of_the_old_one(self):
        a = self.device("a")
        for data in (self.files["image"], b"\x01" * 510 + b"\x55\xaa" + b"corrected" * 9999):
            path = self.put("system.img.gz", gzip.compress(data))
            self.goes(a, "--skip-backup", "--image", path)
            self.assertEqual(read(a)[inst.SYSTEM_START * S:][:len(data)], data)


class Spots(unittest.TestCase):
    def test_where_a_large_file_is_compared(self):
        """An image is mostly empty: comparing its zeros would not show that it is not there."""
        with tempfile.TemporaryDirectory() as d:
            path = os.path.join(d, "image")
            with open(path, "wb") as f:
                f.truncate(40 * inst.LOOK * S)
                for place in (3, 17, 38):
                    f.seek(place * inst.LOOK * S)
                    f.write(b"x")
            self.assertEqual(inst.spots(path, 4), [(n * inst.LOOK, inst.LOOK) for n in (3, 17, 29, 38)])
            with open(path, "ab") as f:                              # its last bytes are always looked at
                f.write(b"end")
            self.assertEqual(sum(inst.spots(path, 4)[-1]), 40 * inst.LOOK + 1)
            os.truncate(path, 5 * S + 1)
            self.assertEqual(inst.spots(path, 4), [(0, 6)])          # a small one whole


class Guided(unittest.TestCase):
    """What keeps someone from staring at a screen that says nothing."""

    def test_edl_missing_is_explained_and_offered(self):
        asked = []
        with self.assertRaises(inst.Stop):
            inst.get_edl("/nowhere/edl", asked.append)               # --edl that does not exist: said, not installed
        self.assertEqual(asked, [])
        old, inst.find_edl = inst.find_edl, lambda given: None
        try:
            with self.assertRaises(inst.Stop) as e:
                inst.get_edl(None, lambda q: asked.append(q) or "n")
        finally:
            inst.find_edl = old
        self.assertIn("to install it", asked[0])
        self.assertIn("run this script again", str(e.exception))

    def test_only_what_is_missing_is_installed(self):
        """libusb with Homebrew only where there is none; the packages of Debian by name, only those not here."""
        for there, brews in ((False, True), (True, False)):
            asked, ran = [], []
            with mock.patch.object(inst.sys, "platform", "darwin"), mock.patch.object(inst, "no_libusb", lambda: not there), \
                    mock.patch.object(inst.shutil, "which", lambda name: "/x/" + name), \
                    mock.patch.object(inst, "find_edl", lambda given: [given] if given else None), \
                    mock.patch.object(inst, "with_bar", lambda label, line: ran.append(line) or (0, "")), \
                    contextlib.redirect_stdout(io.StringIO()):
                self.assertEqual(inst.get_edl(None, lambda q: asked.append(q) or ""), ["edl-venv/bin/edl"])
            self.assertEqual([line[0] == "brew" for line in ran], [True, False, False] if brews else [False, False])
        with mock.patch.object(inst, "no_libusb", lambda: False), \
                mock.patch.object(inst.shutil, "which", lambda name: None if name == "git" else "/x/" + name):
            self.assertIn("git", inst.linux_missing())
            self.assertNotIn("gcc", inst.linux_missing())
            self.assertNotIn("libusb-1.0-0", inst.linux_missing())

    def test_the_installation_of_edl_has_a_bar_that_only_goes_on(self):
        seen = []
        code = ("import time\nfor x in ('  Cloning https://x', '  Building wheel for edl (x): started', "
                "'Successfully built edl', 'Successfully installed edl'):\n    print(x)\n    time.sleep(0.7)")
        with mock.patch.object(inst, "status", lambda msg, pct=None: seen.append(pct)):
            self.assertEqual(inst.with_bar("Installing edl", [sys.executable, "-c", code])[0], 0)
            self.assertEqual(seen, sorted(seen))
            self.assertEqual((seen[0], seen[-1]), (0, 100))
            self.assertTrue({p for p in seen if 42 <= p < 78})
            bad = inst.with_bar("Installing edl", [sys.executable, "-c", "print('no compiler'); raise SystemExit(3)"])
        self.assertEqual((bad[0], bad[1].strip()), (3, "no compiler"))
        self.assertNotEqual(seen[-1], 100)                           # it failed: the bar does not say that it is done

    def test_a_bar_fits_in_the_window(self):
        for columns in (40, 60, 80, 200):
            with mock.patch.object(inst, "TTY", True), contextlib.redirect_stdout(io.StringIO()) as out, \
                    mock.patch.object(inst.shutil, "get_terminal_size", lambda: os.terminal_size((columns, 24))):
                inst.status("Downloading the system, 100 of 369 MB, and more words than there is room for", 100)
                inst.status("x" * 300)
                inst._live = False
            for line in out.getvalue().split("\r\033[K")[1:]:
                self.assertLess(len(re.sub(r"\033\[[0-9;]*m", "", line)), columns)

    def test_the_edl_that_is_installed(self):
        """The commit that was used on a device, the same in the guides; and a Python that it can be installed with."""
        self.assertRegex(inst.EDL_SOURCE, "@[0-9a-f]{40}$")
        for guide in ("flashing.md", "install.md"):
            with open(os.path.join(HERE, "..", "..", "docs", guide), encoding="utf-8") as f:
                self.assertIn(f"pip install {inst.EDL_SOURCE}", f.read())
        with mock.patch.object(sys, "version_info", (3, 9, 6)), contextlib.redirect_stderr(io.StringIO()) as err, \
                self.assertRaises(SystemExit):
            inst.main([])
        self.assertIn("Python 3.10 or newer is needed", err.getvalue())

    def test_an_edl_that_does_not_start_is_said_in_its_own_words(self):
        """And at once: later it would look like a device that does not answer. The one of this script is used then."""
        with tempfile.TemporaryDirectory() as d, contextlib.redirect_stdout(io.StringIO()) as out:
            def program(name, text):
                os.makedirs(os.path.join(d, os.path.dirname(name)), exist_ok=True)
                with open(os.path.join(d, name), "w") as f:
                    f.write("#!/bin/sh\n" + text)
                os.chmod(os.path.join(d, name), 0o755)
                return os.path.join(d, name)

            broken = program("path/edl", "echo Traceback; echo \"NameError: name 'ModuleType' is not defined\"; exit 1")
            cwd = os.getcwd()
            os.chdir(d)
            try:
                with mock.patch.dict(os.environ, PATH=os.path.dirname(broken) + ":/bin:/usr/bin"):
                    self.assertIsNone(inst.find_edl(None))
                    self.assertIn("NameError: name 'ModuleType' is not defined", out.getvalue())
                    with self.assertRaises(inst.Stop):
                        inst.get_edl(broken, lambda q: self.fail("asked"))
                    program("edl-venv/bin/edl", "[ \"$1\" = --help ]\n")
                    self.assertEqual(inst.get_edl(None, lambda q: self.fail("asked")), ["edl-venv/bin/edl"])
            finally:
                os.chdir(cwd)

    def test_waits_for_the_device_without_asking(self):
        with tempfile.TemporaryDirectory() as d:
            emmc = os.path.join(d, "emmc")
            with open(emmc, "wb") as f:
                f.write(stock_table())
            os.environ["FAKE_EMMC"] = emmc
            os.environ.pop("FAKE_FAIL", None)
            looks = iter([False, False, False, True])
            old, inst.usb_seen = inst.usb_seen, lambda: next(looks)
            waits = []
            try:
                edl = inst.Edl([sys.executable, os.path.join(HERE, "fake-edl.py")], ask=lambda _: self.fail("asked"))
                edl.find_device(os.path.join(d, "gpt.bin"), wait=waits.append)
            finally:
                inst.usb_seen = old
            self.assertEqual(len(waits), 3)                          # not on USB three times: no edl started
            with open(emmc + ".log") as f:
                self.assertEqual(len(f.read().splitlines()), 1)
            self.assertEqual(os.path.getsize(os.path.join(d, "gpt.bin")), 34 * S)

    def test_an_edl_that_only_waits_is_given_up(self):
        """Without a device edl prints a dot a second and never ends: that is not a sign of life."""
        code = "import time\nwhile True:\n    print('.', end='', flush=True)\n    time.sleep(0.1)"
        start = time.monotonic()
        self.assertFalse(inst.Edl([sys.executable, "-c", code]).run("ws", quiet=1, timeout=20))
        self.assertLess(time.monotonic() - start, 10)

    def test_a_talkative_edl_does_not_hang(self):
        code = "import sys\nfor i in range(101):\n    sys.stdout.write('x' * 4000 + 'Progress: |###| %d.0%% Write\\r' % i)\n"
        edl = inst.Edl([sys.executable, "-c", code])
        self.assertTrue(edl.run("ws"))
        self.assertIn("100.0%", edl.last)
        edl = inst.Edl([sys.executable, "-c", "import sys; print('USBError\\nSerial: 0x12'); sys.exit(1)"])
        self.assertFalse(edl.run("ws"))
        self.assertEqual(edl.error, "USBError")                      # what the person is told: never a serial number

    def test_the_demo_needs_nothing_and_leaves_nothing(self):
        with tempfile.TemporaryDirectory() as d:
            cwd, old = os.getcwd(), inst.time.sleep
            os.chdir(d)
            inst.time.sleep = lambda s: None           # the bars and the wait for the "device" without their seconds
            clock = iter(range(0, 10 ** 6, 3))
            real, inst.time.monotonic = inst.time.monotonic, lambda: next(clock)
            try:
                self.assertEqual(inst.main(["--demo", "--app", "home-companion", "--edl", "/nowhere/edl"],
                                           ask=lambda q: "yes"), 0)
                self.assertEqual(os.listdir(d), [])
                self.assertEqual(inst.main(["--demo"], ask=lambda q: "no"), 1)
                asked = []
                self.assertEqual(inst.main(["--demo"], ask=lambda q: asked.append(q) or "q"), 1)
                self.assertEqual(len(asked), 1)                  # q at the first question: stopped, nothing more asked
                self.assertIn("Enter", asked[0])
            finally:
                inst.time.sleep, inst.time.monotonic = old, real
                os.chdir(cwd)

    def test_no_room_is_said_before_anything_else(self):
        def with_free(gigabytes, folder):
            free = mock.Mock(free=gigabytes << 30)
            with mock.patch.object(inst.shutil, "disk_usage", return_value=free), \
                    contextlib.redirect_stdout(io.StringIO()) as out:
                code = inst.main(["--backup-dir", folder, "--edl", "/nowhere/edl"], ask=lambda _: self.fail("asked"))
            self.assertEqual(code, 1)
            return "make room" in out.getvalue()

        with tempfile.TemporaryDirectory() as d:
            self.assertTrue(with_free(10, d))
            self.assertFalse(with_free(11, d))
            for n in range(12):                                      # what was read already does not have to fit again
                name = "emmc.bin.tmp" if n == 0 else f"part-{n * inst.PART:08d}.bin"
                with open(os.path.join(d, name), "wb") as f:
                    f.truncate(inst.PART * S)
            self.assertTrue(with_free(4, d))
            self.assertFalse(with_free(5, d))
            with contextlib.redirect_stdout(io.StringIO()) as out:   # and what the disk says is not a traceback
                self.assertEqual(inst.main(["--backup-dir", os.path.join(d, name)]), 1)
            self.assertIn("Stopped: ", out.getvalue())


class FromARelease(Flow):
    """Without --image the files come from a release, each checked against its SHA256SUMS."""

    def setUp(self):
        super().setUp()
        import hashlib
        d = self.tmp.name
        packed = os.path.join(d, "thinksmart-debian-generic-20260101.img.gz")
        with open(self.image, "rb") as f, gzip.open(packed, "wb") as g:
            g.write(f.read())
        self.files = {os.path.basename(packed): packed, "lk2nd-23.1-quiet-cd-18781y.img": self.lk2nd,
                      "debian.splash": self.splash}
        sums = os.path.join(d, "SHA256SUMS")
        with open(sums, "w") as f:
            for name, path in self.files.items():
                with open(path, "rb") as src:
                    f.write(f"{hashlib.sha256(src.read()).hexdigest()}  {name}\n")
        self.files["SHA256SUMS"] = sums
        self.asked, self.fetched = [], []
        self.release = {"tag_name": "v9.9", "assets": [{"name": n, "browser_download_url": "https://x.invalid/" + n}
                                                       for n in self.files]}

        def json(url):
            self.asked.append(url)
            return self.release

        def download(url, path, what=None):
            name = url.rsplit("/", 1)[1]
            self.fetched.append(name)
            with open(self.files[name], "rb") as src, open(path, "wb") as dst:
                dst.write(src.read())

        self.old = inst.http_json, inst.http_download
        inst.http_json, inst.http_download = json, download
        self.addCleanup(lambda: (setattr(inst, "http_json", self.old[0]), setattr(inst, "http_download", self.old[1])))

    def go(self, *extra, answers=("yes",)):
        answers = iter(answers)
        return inst.main(["--backup-dir", self.backup, "--edl", self.edl, "--skip-backup", *extra],
                         ask=lambda _: next(answers))

    def test_latest_release_downloaded_checked_and_written(self):
        self.assertEqual(self.go(), 0)
        self.assertTrue(self.asked[0].endswith("/releases/latest"))
        self.assertEqual(self.at(790528, 8), b"ANDROID!")
        self.assertEqual(self.at(inst.SYSTEM_START, 4), b"\x11" * 4)
        self.assertEqual(self.at(inst.by_name(inst.parse_gpt(self.at(0, 34 * S))[1], "splash")[1] + inst.SPLASH_OFFSET, 8),
                         b"SPLASH!!")
        self.fetched.clear()
        self.assertEqual(self.go("--release", "v9.9"), 0)             # a second run downloads only the sums
        self.assertTrue(self.asked[-1].endswith("/releases/tags/v9.9"))
        self.assertEqual(self.fetched, ["SHA256SUMS"])

    def test_no_splash_and_own_files(self):
        self.assertEqual(self.go("--no-splash"), 0)
        self.assertNotIn("debian.splash", self.fetched)
        self.fetched.clear()
        self.assertEqual(self.go("--image", self.image, "--lk2nd", self.lk2nd), 0)
        self.assertEqual(self.fetched, [])                           # nothing asked of GitHub with one's own files

    def test_a_wrong_checksum_writes_nothing(self):
        with open(self.files["lk2nd-23.1-quiet-cd-18781y.img"], "ab") as f:
            f.write(b"tampered")
        self.assertEqual(self.go(), 1)
        self.assertEqual(self.at(790528, 8), bytes(8))
        self.assertFalse(os.path.exists(os.path.join(self.backup, "lk2nd-23.1-quiet-cd-18781y.img")))

    def test_releases_that_cannot_be_used(self):
        keep = self.release["assets"]
        self.release["assets"] = [a for a in keep if not a["name"].endswith(".img.gz")]
        self.assertEqual(self.go(), 1)                               # no image (a release before v0.6)
        self.release["assets"] = [a for a in keep if a["name"] != "SHA256SUMS"]
        self.assertEqual(self.go(), 1)                               # nothing to check against
        self.release["assets"] = keep + [{"name": "lk2nd-other.img", "browser_download_url": "https://x.invalid/l"}]
        self.assertEqual(self.go(), 1)                               # two lk2nd: which one?
        self.assertEqual(self.at(790528, 8), bytes(8))


class Ticked(unittest.TestCase):
    """--app: the list of ticked applications inside the image file."""

    def image(self, folder, copies=1, body=b""):
        room = inst.TICKED_SIZE - len(inst.TICKED_MAGIC)
        path = os.path.join(folder, "image.img")
        with open(path, "wb") as f:
            f.write(b"\0" * 4096)
            for n in range(copies):
                f.seek((1 << 24) * (n + 1) - 7 + n * 5000)          # one of them across a read boundary
                f.write(inst.TICKED_MAGIC + body + b"\n" * (room - len(body)))
            f.write(b"\0" * 4096)
        return path

    def listed(self, path):
        with open(path, "rb") as f:
            data = f.read()
        out, i = [], data.find(inst.TICKED_MAGIC)
        while i >= 0:
            out.append(data[i + len(inst.TICKED_MAGIC):i + inst.TICKED_SIZE].split())
            i = data.find(inst.TICKED_MAGIC, i + 1)
        return out

    def test_tick_untick_and_size(self):
        with tempfile.TemporaryDirectory() as d:
            path = self.image(d, copies=2)
            size = os.path.getsize(path)
            self.assertEqual(inst.tick_apps(path, ["home-companion", "other.app"]), 2)
            self.assertEqual(self.listed(path), [[b"home-companion", b"other.app"]] * 2)
            self.assertEqual(inst.tick_apps(path, []), 2)             # a later run without --app unticks
            self.assertEqual(self.listed(path), [[], []])
            self.assertEqual(os.path.getsize(path), size)

    def test_refusals(self):
        with tempfile.TemporaryDirectory() as d:
            path = self.image(d)
            for bad in ("Home", "a b", "../x", ""):
                with self.assertRaises(inst.Stop):
                    inst.tick_apps(path, [bad])
            with self.assertRaises(inst.Stop):
                inst.tick_apps(path, ["a" * 60] * 5)                  # no room
            old = os.path.join(d, "old.img")
            with open(old, "wb") as f:
                f.write(b"\0" * 8192)
            with self.assertRaises(inst.Stop):
                inst.tick_apps(old, ["home-companion"])               # an image without the list
            self.assertEqual(inst.tick_apps(old, []), 0)              # nothing to untick is fine

    def test_text_that_only_looks_like_the_list_is_left_alone(self):
        with tempfile.TemporaryDirectory() as d:
            path = os.path.join(d, "image.img")
            with open(path, "wb") as f:
                f.write(inst.TICKED_MAGIC + b"some words of a document\n" + b"x" * 300)
            with open(path, "rb") as f:
                before = f.read()
            with self.assertRaises(inst.Stop):
                inst.tick_apps(path, ["home-companion"])
            with open(path, "rb") as f:
                self.assertEqual(f.read(), before)

    def test_the_file_in_the_image(self):
        with open(os.path.join(HERE, "..", "rootfs", "etc", "thinksmart-setup", "ticked"), "rb") as f:
            data = f.read()
        self.assertEqual(len(data), inst.TICKED_SIZE)
        self.assertEqual(data, inst.TICKED_MAGIC + b"\n" * (inst.TICKED_SIZE - len(inst.TICKED_MAGIC)))


@unittest.skipUnless(shutil.which("curl"), "needs curl")
class InstallSh(unittest.TestCase):
    TOOLS = os.path.abspath(os.path.join(HERE, "..", "tools"))

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.tmp = tmp.name

    def program(self, name, text):
        os.makedirs(os.path.join(self.tmp, "bin"), exist_ok=True)
        with open(os.path.join(self.tmp, "bin", name), "w") as f:
            f.write("#!/bin/sh\n" + text)
        os.chmod(os.path.join(self.tmp, "bin", name), 0o755)

    def go(self, *args, script=os.path.join(TOOLS, "install.py"), **env):
        env = {**os.environ, "TMPDIR": self.tmp, "PYTHONDONTWRITEBYTECODE": "1",
               "THINKSMART_INSTALL_URL": "file://" + script, **env}
        return subprocess.run(["/bin/sh", os.path.join(self.TOOLS, "install.sh"), *args], env=env, text=True,
                              capture_output=True)

    def test_it_runs_in_a_folder_of_its_own(self):
        """In /tmp anybody can leave a gzip.py, and Python takes what is next to a script for its own."""
        with open(os.path.join(self.tmp, "gzip.py"), "w") as f:
            f.write("raise SystemExit('planted')\n")
        r = self.go("--help")
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertIn("--backup-dir", r.stdout)
        self.assertEqual(os.listdir(self.tmp), ["gzip.py"])          # and nothing is left behind

    def test_the_python_that_edl_can_be_installed_with(self):
        old = "import sys; sys.version_info = (3, 9, 6); exec(sys.argv[1])"
        for name in ("python3", "python", *(f"python3.{n}" for n in range(10, 16))):
            self.program(name, f'exec {sys.executable} -c "{old}" "$2"\n')              # as python3 is on a Mac
        path = os.path.join(self.tmp, "bin") + os.pathsep + os.environ["PATH"]
        r = self.go("--help", PATH=path)
        self.assertEqual(r.returncode, 1, r.stdout + r.stderr)
        self.assertIn("Python 3.10 or newer is needed", r.stdout)
        self.program("python3.12", f'exec {sys.executable} "$@"\n')
        r = self.go("--help", PATH=path)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)

    def test_the_line_that_runs_it_again(self):
        probe = os.path.join(self.tmp, "probe.py")
        with open(probe, "w") as f:
            f.write("import os\nprint(os.environ['THINKSMART_COMMAND'])\n")
        self.assertRegex(self.go(script=probe).stdout, r"^curl -fsSL https://\S+/tools/install\.sh \| sh -s --\n$")


if __name__ == "__main__":
    unittest.main()
