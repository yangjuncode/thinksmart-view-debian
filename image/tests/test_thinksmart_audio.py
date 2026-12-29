# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 Andrea Mattera
"""thinksmart-audio: the volume as people write it, and "audio ready" only when it is."""
import os
import subprocess
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
AUDIO = os.path.join(HERE, "..", "rootfs", "usr", "local", "sbin", "thinksmart-audio")
VOLUME_MODE = "sys/module/snd_soc_tas5782m/parameters/volume_mode"


class Audio(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.d = self.tmp.name
        self.write("proc/modules", "snd_soc_tas5782m 40960 1 - Live 0x0\n")
        self.write("proc/asound/cards", " 0 [cd18781y       ]: cd-18781y - cd-18781y\n")
        self.write(VOLUME_MODE, "0\n")
        # the real script, with the files of the system in a folder of the test
        with open(AUDIO, encoding="utf-8") as f:
            script = f.read()
        for path in ("/proc/", "/sys/", "/var/lib/"):
            self.assertIn(path, script)
            script = script.replace(path, self.d + path)
        self.write("thinksmart-audio", script)
        # the commands say what they were asked; those that match a line of "broken" fail
        for name in ("alsaucm", "amixer", "aplay", "modprobe"):
            self.write("bin/" + name, f'#!/bin/sh\nline="{name} $*"\necho "$line" >> "{self.d}/asked"\n'
                                      f'! echo "$line" | grep -qf "{self.d}/broken"\n')
        self.write("bin/sleep", "#!/bin/sh\n")
        for name in os.listdir(os.path.join(self.d, "bin")):
            os.chmod(os.path.join(self.d, "bin", name), 0o755)

    def write(self, name, text):
        path = os.path.join(self.d, name)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "w", encoding="utf-8") as f:
            f.write(text)

    def run_it(self, saved=None, broken="", **settings):
        """Runs the service; returns (exit code, last line of its log, amplifier level, softvol level)."""
        self.write("asked", "")
        self.write("broken", broken)
        if saved is not None:
            self.write("var/lib/thinksmart/volume", saved)
        env = {k: v for k, v in os.environ.items() if not k.startswith("VOLUME")}
        env.update(settings, PATH=self.d + "/bin:" + os.environ["PATH"])
        r = subprocess.run(["sh", os.path.join(self.d, "thinksmart-audio")], env=env, text=True, stdout=subprocess.PIPE,
                           stderr=subprocess.STDOUT, timeout=60)
        self.log = r.stdout
        with open(os.path.join(self.d, "asked"), encoding="utf-8") as f:
            self.asked = f.read().splitlines()
        levels = [[line.rsplit(" ", 1)[1] for line in self.asked if words in line] or [None]
                  for words in (" sset Speaker Amp Master ", " cset name=Master Playback Volume ")]
        return (r.returncode, self.log.splitlines()[-1], levels[0][-1], levels[1][-1])

    def test_the_volume_as_people_write_it(self):
        """/etc/default/thinksmart-audio: the amplifier starts muted, so a value that is not understood is no sound."""
        for written, amplifier in (("40", "61"), ("50%", "65"), ("08", "48"), ("009", "49"), ("2.5%", "46"),
                                   ("50 # evening", "65"), ("0%", "0"), ("00", "0"), ("100%", "85")):
            with self.subTest(written):
                code, last, level, softvol = self.run_it(VOLUME=written)
                self.assertEqual((code, level, softvol), (0, amplifier, "100%"), self.log)
                self.assertTrue(last.startswith("audio ready (module already loaded by udev, volume "), last)
                self.assertNotIn("is not a percent", self.log)
        for written in ("150", "101", "1000", "loud", "-5", "%"):
            with self.subTest(written):
                self.assertEqual(self.run_it(VOLUME=written)[::2], (0, "61"), self.log)
                self.assertIn(f"VOLUME={written} is not a percent, using 40\n", self.log)
        self.assertEqual(self.run_it(VOLUME="")[::2], (0, "61"))
        self.assertEqual(self.run_it()[::2], (0, "61"))
        self.assertNotIn("is not a percent", self.log)

    def test_the_volume_an_application_saved_comes_first(self):
        for saved, amplifier in (("55\n", "67"), ("55", "67"), (" 55 %\r\n", "67"), ("08\n", "48"), ("0\n", "0")):
            with self.subTest(saved):
                code, last, level, _ = self.run_it(saved, VOLUME="20")
                self.assertEqual((code, level), (0, amplifier), self.log)
                self.assertIn(f"from {self.d}/var/lib/thinksmart/volume on amplifier", last)
        for saved in ("", "\n", "101\n", "null\n"):
            with self.subTest(saved):
                code, last, level, _ = self.run_it(saved, VOLUME="20%")
                self.assertEqual((code, level), (0, "53"), self.log)
                self.assertIn("volume 20% from VOLUME on amplifier", last)
                self.assertIn("volume is not valid, using VOLUME=20\n", self.log)

    def test_ready_only_when_it_is(self):
        """The last line of the log and the state of the unit are where people look when there is no sound."""
        steps = self.run_it() and self.asked
        for broken in ("alsaucm .* _verb", "sset Speaker Amp Master"):
            with self.subTest(broken):
                code, last, *_ = self.run_it(broken=broken + "\n")
                self.assertEqual((code, last.split(" (")[0]), (1, "audio NOT ready"), self.log)
                self.assertNotIn("audio ready", self.log)
                self.assertEqual(self.asked, steps)              # what still can work is set all the same
        # these are said, but the sound and the microphones are there without them
        for broken in ("_boot", "TX[12] Digital", "aplay", "cset name=Master Playback"):
            with self.subTest(broken):
                code, last, level, _ = self.run_it(broken=broken + "\n")
                self.assertEqual((code, last.split(" (")[0], level), (0, "audio ready", "61"), self.log)

    def test_an_old_driver_without_a_volume(self):
        os.remove(os.path.join(self.d, VOLUME_MODE))
        self.assertEqual(self.run_it(VOLUME="30%")[::2], (0, "85"))
        self.assertEqual(self.run_it(VOLUME="30%")[3], "30%")
        # there the volume is on this control: not set, the speaker would play at any volume
        code, last, *_ = self.run_it(broken="cset name=Master Playback\n", VOLUME="30%")
        self.assertEqual((code, last.split(" (")[0]), (1, "audio NOT ready"), self.log)

    def test_no_card(self):
        self.write("proc/asound/cards", "--- no soundcards ---\n")
        code, last, level, _ = self.run_it()
        self.assertEqual((code, level), (1, None))
        self.assertIn("sound card cd-18781y missing after 30 s", last)


if __name__ == "__main__":
    unittest.main()
