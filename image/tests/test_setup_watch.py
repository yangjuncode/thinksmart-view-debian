# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 Andrea Mattera
"""thinksmart-setup-watch: the Wi-Fi setup starts by itself when a saved network stays away."""
import os
import subprocess
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
ROOTFS = os.path.join(HERE, "..", "rootfs")
WATCH = os.path.join(ROOTFS, "usr", "local", "sbin", "thinksmart-setup-watch")
STARTED = "--no-block start thinksmart-setup.service"


class Watch(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.d = self.tmp.name
        # the script as it is, with a /run of its own that holds nothing yet, as after a start of the device
        os.mkdir(os.path.join(self.d, "run"))
        self.stamp = os.path.join(self.d, "run", "thinksmart-setup-watch")
        with open(WATCH) as f:
            self.set(watch=f.read().replace("/run/", self.d + "/run/"))
        self.set(defaults="OFFLINE_MINUTES=10\n", devices="wifi:disconnected\nloopback:unmanaged\n",
                 radio="enabled\n", active="1\n", needed="1\n")
        self.tool("nmcli", 'case "$*" in *radio*) cat "$D/radio" ;; *) cat "$D/devices" ;; esac')
        self.tool("systemctl",
                  'case "$1" in is-active) exit "$(cat "$D/active")" ;; *) echo "$*" >> "$D/started" ;; esac')
        self.tool("is-needed", 'exit "$(cat "$D/needed")"')      # 1 = a network is saved

    def tearDown(self):
        self.tmp.cleanup()

    def set(self, **files):
        for name, text in files.items():
            with open(os.path.join(self.d, name), "w") as f:
                f.write(text)

    def tool(self, name, body):
        path = os.path.join(self.d, name)
        with open(path, "w") as f:
            f.write(f'#!/bin/sh\nD="{self.d}"\n{body}\n')
        os.chmod(path, 0o755)

    def check(self, times=1):
        """The script, as the timer runs it every minute -> what it has started so far."""
        env = dict(os.environ, PATH=self.d + ":" + os.environ["PATH"], SETUP_DEFAULTS=os.path.join(self.d, "defaults"),
                   SETUP_NEEDED=os.path.join(self.d, "is-needed"))
        for _ in range(times):
            r = subprocess.run(["sh", os.path.join(self.d, "watch")], env=env, check=True, capture_output=True)
            self.assertEqual(r.stderr, b"")                           # it would be a line a minute in the journal
        try:
            with open(os.path.join(self.d, "started")) as f:
                return f.read().strip()
        except FileNotFoundError:
            return ""

    def test_a_setup_cut_short_before_the_login_comes_back(self):
        """thinksmart-setup-needed: a network is saved, but nobody can log in yet."""
        mark = os.path.join(self.d, "unfinished")

        def needed():
            return subprocess.run(["sh", os.path.join(os.path.dirname(WATCH), "thinksmart-setup-needed")], text=True,
                                  env=dict(os.environ, SETUP_UNFINISHED=mark), capture_output=True)
        self.assertNotIn("did not get to a login", needed().stdout)
        with open(mark, "w"):
            pass
        self.assertEqual((needed().returncode, needed().stdout),
                         (0, "the last setup did not get to a login: starting the Wi-Fi setup\n"))

    def test_starts_after_ten_minutes_without_a_network(self):
        with open(os.path.join(ROOTFS, "etc", "systemd", "system", "thinksmart-setup-watch.timer")) as f:
            self.assertIn("\nOnUnitActiveSec=1min\n", f.read())      # one check is one minute
        self.assertEqual(self.check(10), "")                          # the first one may come right after the loss
        self.assertEqual(self.check(), STARTED)
        self.assertFalse(os.path.exists(self.stamp))                  # the next outage is counted from its start

    def test_time_suspended_does_not_count(self):
        """The router goes off in the evening, the device is suspended for the night, the router needs a while."""
        self.check(2)
        os.utime(self.stamp, (0, 0))
        self.assertEqual(self.check(8), "")
        self.assertEqual(self.check(), STARTED)

    def test_a_connection_in_between_starts_the_count_again(self):
        self.check(5)
        self.set(devices="wifi:connected\n")
        self.check()
        self.set(devices="wifi:disconnected\n")
        self.assertEqual(self.check(10), "")
        self.assertEqual(self.check(), STARTED)

    def test_trying_to_connect_is_not_being_connected(self):
        """A new password on the router: NetworkManager tries the saved network again and again."""
        self.set(devices="wifi:connecting (getting IP configuration)\n")
        self.assertEqual(self.check(11), STARTED)

    def test_ethernet_counts_as_online(self):
        self.set(devices="wifi:disconnected\nethernet:connected\n")
        self.assertEqual(self.check(30), "")

    def test_never_when_off_running_unsaved_or_radio_off(self):
        for change in ({"defaults": "OFFLINE_MINUTES=0\n"}, {"active": "0\n"}, {"needed": "0\n"},
                       {"radio": "disabled\n"}, {"defaults": "OFFLINE_MINUTES=soon\n"}):
            with self.subTest(change):
                self.setUp()
                self.set(**change)
                self.assertEqual(self.check(30), "")

    def test_the_minutes_of_the_settings(self):
        self.set(defaults="OFFLINE_MINUTES=2\n")
        self.assertEqual(self.check(2), "")
        self.assertEqual(self.check(), STARTED)


if __name__ == "__main__":
    unittest.main()
