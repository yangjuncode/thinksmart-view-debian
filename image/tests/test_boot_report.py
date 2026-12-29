# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 Andrea Mattera
"""thinksmart-boot-report: one line for every boot, and why a slow one was slow."""
import os
import subprocess
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
REPORT = os.path.join(HERE, "..", "rootfs", "usr", "local", "sbin", "thinksmart-boot-report")
CPU = "root/sys/devices/system/cpu/"


class BootReport(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.d = self.tmp.name
        self.write(CPU + "online", "0-7\n")
        self.write(CPU + "cpufreq/policy0/scaling_cur_freq", "1689600\n")
        self.write(CPU + "cpufreq/policy0/cpuinfo_cur_freq", "1689600\n")
        self.write(CPU + "cpufreq/policy0/stats/time_in_state", "652800 12\n1689600 300\n")
        self.write("root/sys/class/thermal/thermal_zone0/temp", "41000\n")
        self.write("dmesg", "[    0.871730] clk: Disabling unused clocks\n"
                            "[    0.965845] cpufreq: cpufreq_policy_online: CPU0: running at 1689600 KHz\n")
        self.write("out/default-target", "")                    # multi-user.target has been reached
        for name in ("dmesg", "systemctl"):
            os.chmod(self.write("bin/" + name, f'#!/bin/sh\ncat "{self.d}/{name}"\n'), 0o755)
        os.chmod(self.write("bin/sleep", "#!/bin/sh\n"), 0o755)

    def write(self, name, text):
        path = os.path.join(self.d, name)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "w", encoding="utf-8") as f:
            f.write(text)
        return path

    def run_it(self, finished=13840005, **settings):
        """Runs the service; returns what it writes in the journal, line by line."""
        self.write("systemctl", "KernelTimestampMonotonic=0\nInitRDTimestampMonotonic=0\n"
                                f"UserspaceTimestampMonotonic=6004000\nFinishTimestampMonotonic={finished}\n")
        env = dict(os.environ, PATH=self.d + "/bin:" + os.environ["PATH"], ROOT=self.d + "/root",
                   RUNTIME_DIRECTORY=self.d + "/out", **settings)
        r = subprocess.run(["sh", REPORT], env=env, text=True, capture_output=True, timeout=60)
        self.assertEqual((r.returncode, r.stderr), (0, ""))
        return r.stdout.splitlines()

    def test_a_normal_boot_is_one_line(self):
        line, = self.run_it()
        self.assertTrue(line.startswith("<6>boot 13.840s (kernel 6.004s + userspace 7.836s); CPU benchmark "), line)
        self.assertTrue(line.endswith("; cpu0 1689600 kHz (hw 1689600), online 0-7, max 41 C; "
                                      "unused clocks off 0.871730s, cpufreq 0.965845s: clocks before cpufreq"), line)

    def test_a_slow_boot_says_why(self):
        line, *details = self.run_it(finished=31000000)
        self.assertTrue(line.startswith("<4>SLOW boot 31.000s "), line)
        self.assertIn("; SLOW: total above 30s (", line)
        self.assertTrue(details[0].startswith("<6>sample t="), details)
        self.assertIn("<6>policy0 time_in_state (kHz:10ms) 652800:12 1689600:300", details)
        line, *_ = self.run_it(finished=0, MAX_WAIT="0")
        self.assertTrue(line.startswith("<4>SLOW boot not finished after "), line)

    def test_a_setting_that_is_not_a_number_is_the_default(self):
        """It never fails: with 08 every boot was without its line."""
        for name in ("SLOW_TOTAL", "SLOW_RATIO", "SLOW_BENCH_MS", "BENCH_LOOPS", "MAX_WAIT"):
            for value in ("08", "30s", "ten", "-1", ""):
                with self.subTest(**{name: value}):
                    line, = self.run_it(**{name: value})
                    self.assertTrue(line.startswith("<6>boot 13.840s "), line)


if __name__ == "__main__":
    unittest.main()
