# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 Andrea Mattera
"""The status on the screen when nothing else is there: thinksmart-console in a terminal of its own, with a made-up
status, and thinksmart-console-back with the kernel's answers made up."""
import importlib.machinery
import importlib.util
import io
import os
import pty
import select
import shutil
import signal
import struct
import subprocess
import sys
import tempfile
import time
import unittest
from unittest import mock

ROOTFS = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "rootfs")
CONSOLE = os.path.join(ROOTFS, "usr/local/sbin/thinksmart-console")
BACK = os.path.join(ROOTFS, "usr/local/sbin/thinksmart-console-back")

sys.dont_write_bytecode = True
_loader = importlib.machinery.SourceFileLoader("thinksmart_console_back", BACK)
_spec = importlib.util.spec_from_loader("thinksmart_console_back", _loader)
back = importlib.util.module_from_spec(_spec)
_loader.exec_module(back)


class Status(unittest.TestCase):
    """The script as it is, but for the programs it starts and its file in /run."""

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.d = tmp.name
        self.write("network", "not connected")
        # the network is read at the beginning, drawing takes a while
        self.tool("setup", 'n=$(cat "$D/network"); : > "$D/drawing"; sleep 0.5; echo "status: $n"; rm "$D/drawing"')
        self.tool("login", 'echo "login for: $*"')
        with open(CONSOLE) as f:
            text = f.read()
        for real, ours in (("/usr/local/sbin/thinksmart-setup", "setup"), ("/bin/login", "login"), ("/run/", "")):
            self.assertIn(real, text)
            text = text.replace(real, os.path.join(self.d, ours))
        self.write("console", text)
        self.screen, terminal = pty.openpty()
        self.addCleanup(os.close, self.screen)
        # the image's /bin/sh: a signal ends the "read" of dash, not that of bash
        self.p = subprocess.Popen([shutil.which("dash") or "sh", os.path.join(self.d, "console")], stdin=terminal,
                                  stdout=terminal, stderr=terminal, start_new_session=True)
        self.addCleanup(self.p.wait)
        self.addCleanup(self.p.kill)
        os.close(terminal)
        self.seen = ""

    def write(self, name, text):
        with open(os.path.join(self.d, name), "w") as f:
            f.write(text)

    def tool(self, name, body):
        self.write(name, f'#!/bin/sh\nD="{self.d}"\n{body}\n')
        os.chmod(os.path.join(self.d, name), 0o755)

    def wait_for(self, text, seconds=5):
        end = time.monotonic() + seconds
        while text not in self.seen and time.monotonic() < end:
            if select.select([self.screen], [], [], 0.1)[0]:
                self.seen += os.read(self.screen, 4096).decode()
        self.assertIn(text, self.seen)

    def connected(self):
        """What NetworkManager's dispatcher does."""
        self.write("network", "Home")
        with open(os.path.join(self.d, "thinksmart-console.pid")) as f:
            os.kill(int(f.read()), signal.SIGUSR1)

    def test_a_change_of_network_draws_it_again(self):
        self.wait_for("status: not connected")
        time.sleep(0.3)
        self.connected()
        self.wait_for("status: Home")

    def test_a_change_while_it_is_being_drawn_is_not_lost(self):
        """At boot the network often comes just then: "not connected" would stay until the next change."""
        while not os.path.exists(os.path.join(self.d, "drawing")):
            time.sleep(0.01)
        self.connected()
        self.wait_for("status: Home")

    def test_after_the_start_it_is_drawn_again_by_itself(self):
        """Without a network nobody sends the signal, and "connecting" would stay."""
        self.wait_for("status: not connected")
        self.p.kill()
        self.p.wait()
        with open(os.path.join(self.d, "console")) as f:
            text = f.read()
        self.assertIn("/proc/uptime", text)
        self.write("uptime", "39.50 100.00\n")
        self.write("console", text.replace("/proc/uptime", os.path.join(self.d, "uptime")))
        self.write("network", "connecting")
        screen, terminal = pty.openpty()
        self.addCleanup(os.close, screen)
        self.screen, self.seen = screen, ""
        p = subprocess.Popen([shutil.which("dash") or "sh", os.path.join(self.d, "console")], stdin=terminal,
                             stdout=terminal, stderr=terminal, start_new_session=True)
        self.addCleanup(p.wait)
        self.addCleanup(p.kill)
        os.close(terminal)
        self.wait_for("status: connecting")
        self.write("network", "gone")
        self.wait_for("status: gone")

    @unittest.skipUnless(shutil.which("setsid"), "no setsid")
    def test_a_name_typed_goes_to_login(self):
        self.wait_for("status: not connected")
        os.write(self.screen, b"alex\n")
        self.wait_for("login for: -- alex")
        self.assertIn("\033[?25h", self.seen)                         # the status had hidden the cursor
        self.assertEqual(self.p.wait(5), 0)                           # the service starts a fresh one


class Back(unittest.TestCase):
    """What thinksmart-console-back does when the kernel says that a terminal is in text mode again."""

    def events(self, *terminals, setup_runs=False, front=1, graphics=0):
        """-> what it does, for the terminals the kernel names one after the other; front: the one at its start."""
        did, coming = [], list(terminals)

        def ioctl(tty, op, arg):
            if op == back.VT_WAITEVENT:
                self.assertEqual(struct.unpack("7I", arg)[0], back.VT_EVENT_UNBLANK)
                if not coming:
                    raise SystemExit
                vt = coming.pop(0)
                if vt == "suspended":
                    raise InterruptedError
                struct.pack_into("3I", arg, 0, back.VT_EVENT_UNBLANK, vt, vt)
            elif op == back.VT_GETSTATE:
                struct.pack_into("3H", arg, 0, front, 0, 0)
            elif op == back.KDGETMODE:
                struct.pack_into("I", arg, 0, graphics)
            else:
                did.append((op, arg))
        with tempfile.NamedTemporaryFile() as state, mock.patch.object(back.fcntl, "ioctl", ioctl), \
                mock.patch.object(back.os, "kill", lambda pid, sig: did.append((pid, sig))), \
                mock.patch.object(back, "open", lambda *a, **k: io.BytesIO(), create=True), \
                mock.patch.object(back, "SETUP_RUNS", state.name if setup_runs else state.name + "-no"), \
                self.assertRaises(SystemExit):
            back.main(4242, 8)
        return did

    def test_an_application_stopped_on_the_terminal_of_the_status(self):
        self.assertEqual(self.events(1), [(4242, signal.SIGUSR2)])    # fbterm draws; no change of terminal
        self.assertEqual(self.events(1, setup_runs=True), [(4242, signal.SIGUSR2)])

    def test_an_application_installed_from_the_page_stopped_on_the_terminal_of_the_setup(self):
        self.assertEqual(self.events(8), [(back.VT_ACTIVATE, 1)])
        self.assertEqual(self.events(8, setup_runs=True), [])         # the setup draws there by itself

    def test_the_application_stopped_before_it_started(self):
        self.assertEqual(self.events(front=8), [(back.VT_ACTIVATE, 1)])
        self.assertEqual(self.events(front=8, setup_runs=True), [])
        self.assertEqual(self.events(front=8, graphics=1), [])        # an application has the screen
        self.assertEqual(self.events(front=7), [])

    def test_the_other_terminals_are_left_alone(self):
        self.assertEqual(self.events(2, 7, 63), [])

    def test_it_is_still_there_after_a_suspension(self):
        self.assertEqual(self.events("suspended", 1), [(4242, signal.SIGUSR2)])


class Unit(unittest.TestCase):
    def test_it_never_gives_up_and_never_takes_the_screen(self):
        section, keys = "", {}
        with open(os.path.join(ROOTFS, "etc/systemd/system/thinksmart-console.service")) as f:
            for line in f.read().replace("\\\n", " ").splitlines():
                if line.startswith("["):
                    section = line
                elif "=" in line and not line.startswith("#"):
                    keys[section, line.split("=")[0]] = line.split("=", 1)[1]
        self.assertEqual(keys["[Unit]", "StartLimitIntervalSec"], "0")    # systemd ignores it in [Service]
        self.assertEqual(keys["[Service]", "TTYReset"], "no")
        start = keys["[Service]", "ExecStart"]
        self.assertIn("until [ -e /dev/fb0 ]", start)
        self.assertIn("/usr/local/sbin/thinksmart-console-back $$$$ &", start)   # $$$$: systemd makes $$ of it


if __name__ == "__main__":
    unittest.main()
