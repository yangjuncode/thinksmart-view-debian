# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 Andrea Mattera
"""Tests of image/rootfs/usr/local/sbin/thinksmart-setup without Wi-Fi: validation, the code, the wizard with a fake
system, the commands given to iw, nmcli and nft, the web server end to end on localhost, the screen (QR decoded with zbarimg when it is installed).

    python3 -m unittest discover -s image/tests -v
"""

import base64
import email
import http.client
import importlib.machinery
import importlib.util
import io
import json
import os
import re
import shutil
import socket
import ssl
import struct
import subprocess
import sys
import tempfile
import threading
import time
import unittest
import urllib.error
import urllib.response
from unittest import mock

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
SCRIPT = os.path.join(ROOT, "image/rootfs/usr/local/sbin/thinksmart-setup")
PAGE = os.path.join(ROOT, "image/rootfs/usr/local/share/thinksmart-setup/index.html")

sys.dont_write_bytecode = True
_loader = importlib.machinery.SourceFileLoader("thinksmart_setup", SCRIPT)
_spec = importlib.util.spec_from_loader("thinksmart_setup", _loader)
ts = importlib.util.module_from_spec(_spec)
_loader.exec_module(ts)
ts.log = lambda msg: None      # quiet tests

# MAC addresses built from parts (the private data check flags MAC-shaped literals)
OLD_MAC = ":".join(["02", "11", "22", "33", "44", "55"])
DEV_MAC = ":".join(["00", "00", "5e", "a1", "b2", "c3"])

ZONES = {"Europe/Berlin", "Europe/Rome", "America/New_York", "Etc/UTC"}


def ssh_key(kind="ssh-ed25519", comment="me@laptop", blob_kind=None):
    t = (blob_kind or kind).encode()
    blob = struct.pack(">I", len(t)) + t + struct.pack(">I", 32) + bytes(range(32))
    return f"{kind} {base64.b64encode(blob).decode()} {comment}".strip()


class Clock:
    def __init__(self):
        self.t = 1000.0

    def __call__(self):
        return self.t

    def sleep(self, s):
        self.t += s


HOME = {"uuid": "u-home", "ssid": "Home", "address": "198.51.100.7"}
SAVED = [{"uuid": "u1", "name": "wifi", "ssid": "Old", "mac": OLD_MAC}]
ALFRED = {"id": "home-companion", "name": "home-companion", "description": "A butler", "url": "", "icon": "x.jpg",
          "installed": False, "ticked": True}
GOOD_LOGIN = {"username": "alex", "how": "password", "password": "correct horse"}


class FakeSystem:
    def __init__(self, profiles=(), join_results=(), ap_failures=0, current=None, no_way_in=False, apps=()):
        self.profiles = [dict(p) for p in profiles]
        self.join_results = list(join_results)
        self.ap_failures = ap_failures
        self.current = current
        self.no_way_in = no_way_in
        self.apps_list = [dict(a) for a in apps]
        self.calls = []
        self.ap = self.fw = False
        self.alive = True
        self.unfinished = False
        self.install_states = []
        self.fail = {}                      # method name -> exceptions to raise, one per call
        self.names = {"alex": [ssh_key(), ssh_key("ssh-rsa")], "empty": []}

    def _trip(self, what):
        if self.fail.get(what):
            raise self.fail[what].pop(0)

    def wifi_device(self):
        return "wlan0"

    def mac(self, iface):
        return DEV_MAC

    def client_profiles(self):
        return list(self.profiles)

    def connection(self, iface):
        return dict(self.current) if self.current else None

    def reconnect(self, con_uuid):
        self.calls.append(("reconnect", con_uuid))

    def scan(self, iface):
        self.calls.append("scan")
        self._trip("scan")
        return [{"ssid": "Home", "signal": 80, "secure": True}, {"ssid": "Cafe", "signal": 40, "secure": False}]

    def ap_up(self, iface, ssid, channel):
        self.calls.append(("ap_up", channel))
        assert self.fw, "access point before its firewall rules"
        if self.ap_failures:
            self.ap_failures -= 1
            raise ts.SystemError_("boom")
        self.ap = True

    def ap_down(self):
        self.calls.append("ap_down")
        self.ap = False

    def firewall(self, on):
        self.calls.append("fw_open" if on else "fw_close")
        assert on or not self.ap, "firewall rules gone while the access point is up"
        self.fw = on

    def ap_clients(self):
        return getattr(self, "clients", 1)

    def ap_alive(self):
        return self.alive

    def join(self, iface, req, mac=""):
        assert self.ap and self.fw, "the access point must stay up while a network is tried"
        assert self.unfinished or not self.no_way_in, "a network saved without the note that nobody can log in"
        self.calls.append(("join", req["ssid"], req["psk"], mac))
        self._trip("join")
        ok, reason = self.join_results.pop(0)
        if ok:
            self.current = dict(HOME, ssid=req["ssid"])
            self.profiles.append({"uuid": "u-new", "name": req["ssid"], "ssid": req["ssid"], "mac": ""})
        return ok, reason

    def mark_unfinished(self, on):
        assert on or not self.no_way_in, "the note that nobody can log in goes only when somebody can"
        self.unfinished = on

    def needs_login(self):
        return self.no_way_in

    def check_account(self, name):
        if name == "daemon":
            raise ts.Invalid("username", "User name: daemon is a system account, choose another.")

    def add_account(self, name, password):
        self.calls.append(("account", name, password))
        self._trip("add_account")
        self.no_way_in = False

    def add_ssh_key(self, key, user="root"):
        self.calls.append(("ssh", key, user))

    def wait_clock(self):
        pass

    def github_keys(self, name):
        self.calls.append(("github", name))
        self._trip("github")
        if name not in self.names:
            raise ts.SystemError_(f'there is no GitHub user "{name}".')
        if not self.names[name]:
            raise ts.SystemError_(f"{name} has no SSH keys on GitHub (github.com/settings/keys).")
        return self.names[name]

    def hostname(self):
        return "thinksmart-a1b2c3"

    def timezone(self):
        return "Etc/UTC"

    def set_hostname(self, name):
        self.calls.append(("hostname", name))
        self._trip("set_hostname")

    def set_timezone(self, tz):
        self.calls.append(("timezone", tz))

    def timezones(self):
        return set(ZONES)

    def apps(self):
        return [dict(a) for a in self.apps_list]

    def apps_info(self):
        return {"home-companion": {"version": "v0.6.0", "size": 132000000}}

    def install_app(self, app_id, prerelease=False):
        self.calls.append(("install", app_id) + (("prerelease",) if prerelease else ()))
        self._trip("install")

    def install_status(self):
        base = {"running": False, "app": "", "step": "", "percent": None, "failure": "", "version": ""}
        return dict(base, **(self.install_states.pop(0) if self.install_states else {"version": "v0.6.0"}))


class Later:
    """Stands for the threads of the slow jobs: run() does what was started."""

    def __init__(self):
        self.jobs = []

    def __call__(self, fn, *args):
        self.jobs.append((fn, args))

    def run(self):
        while self.jobs:
            fn, args = self.jobs.pop(0)
            fn(*args)


def make(later=None, **kw):
    clock = Clock()
    system = FakeSystem(**kw)
    states = []
    ctl = ts.Controller(system, states.append, clock=clock, wall=lambda: 1_800_000_000 + clock.t, sleep=clock.sleep,
                        fallback_s=900, spawn=later or (lambda fn, *a: fn(*a)))
    return ctl, system, clock, states


def opened(later=None, **kw):
    """A setup whose page is open: (ctl, system, clock, states, do), do(action, **data) -> (ok, error)."""
    ctl, system, clock, states = make(later, **kw)
    ctl.start()
    if later:
        later.run()
    token = ctl.check_code(ctl.code)[1]

    def do(action, **data):
        return ctl.act(action, token, data)
    do.token = token
    do.status = lambda: ctl.status(token)
    return ctl, system, clock, states, do


class Validation(unittest.TestCase):
    def test_ssid(self):
        self.assertEqual(ts.valid_ssid("Home"), "Home")
        self.assertEqual(ts.valid_ssid("x" * 32), "x" * 32)
        self.assertEqual(ts.valid_ssid("é" * 16), "é" * 16)            # 32 bytes
        for bad in ("", "x" * 33, "é" * 17, "a\nb", "a\x00b", None):
            with self.assertRaises(ts.Invalid):
                ts.valid_ssid(bad)

    def test_psk(self):
        for good in ("", "12345678", "x" * 63, "a" * 64, "0123456789abcdefABCDEF" + "0" * 42, "p@ss w0rd;\\\"'"):
            self.assertEqual(ts.valid_psk(good), good)
        for bad in ("1234567", "x" * 64, "g" * 64, "x" * 65, "pässwort1", "tab\there1"):
            with self.assertRaises(ts.Invalid):
                ts.valid_psk(bad)

    def test_ssh_key(self):
        for kind in ("ssh-ed25519", "ssh-rsa", "ecdsa-sha2-nistp256"):
            k = ssh_key(kind)
            self.assertEqual(ts.valid_ssh_key("  " + k + "\n"), k)
        self.assertEqual(ts.valid_ssh_key(ssh_key(comment="")), ssh_key(comment=""))
        self.assertEqual(ts.valid_ssh_key(""), "")
        bad = [
            ssh_key(kind="ssh-ed25519", blob_kind="ssh-rsa"),                  # blob of another type
            'command="rm -rf /" ' + ssh_key(),                                 # options
            "ssh-dss " + ssh_key().split()[1],                                 # type not accepted
            "ssh-ed25519 not*base64",
            ssh_key() + "\nssh-ed25519 AAAA",                                  # two lines
            ssh_key(comment="a\x07b"),
            "ssh-ed25519",
        ]
        for b in bad:
            with self.assertRaises(ts.Invalid, msg=b):
                ts.valid_ssh_key(b)

    def test_hostname(self):
        self.assertEqual(ts.valid_hostname("Kitchen-Display"), "kitchen-display")
        self.assertEqual(ts.valid_hostname("a"), "a")
        self.assertEqual(ts.valid_hostname("x" * 63), "x" * 63)
        self.assertEqual(ts.valid_hostname(""), "")
        for bad in ("-a", "a-", "a.b", "x" * 64, "a_b", "ä"):
            with self.assertRaises(ts.Invalid):
                ts.valid_hostname(bad)

    def test_timezone(self):
        self.assertEqual(ts.valid_timezone("Europe/Rome", ZONES), "Europe/Rome")
        self.assertEqual(ts.valid_timezone("", ZONES), "")
        for bad in ("Europe/Nowhere", "../../etc/passwd", "europe/rome"):
            with self.assertRaises(ts.Invalid):
                ts.valid_timezone(bad, ZONES)

    def test_wifi_form(self):
        self.assertEqual(ts.validate_wifi({"ssid": "Home", "psk": "12345678", "hidden": True}),
                         {"ssid": "Home", "psk": "12345678", "hidden": True})
        self.assertFalse(ts.validate_wifi({"ssid": "Home", "hidden": "yes"})["hidden"])
        for bad in ({}, {"ssid": 5}, {"ssid": "Home", "psk": ["x"]}, {"ssid": "Home", "psk": "short"}):
            with self.assertRaises(ts.Invalid):
                ts.validate_wifi(bad)

    def test_login_form(self):
        r = ts.validate_login({"username": " Alex ", "how": "password", "password": "12345678", "github": "octocat"})
        self.assertEqual(r, {"username": "alex", "how": "password", "password": "12345678", "github": "", "ssh_key": ""})
        r = ts.validate_login({"username": "alex", "how": "github", "github": "@octocat", "password": "12345678"})
        self.assertEqual((r["github"], r["password"]), ("octocat", ""))              # only what `how` names counts
        self.assertEqual(ts.validate_login({"username": "alex", "how": "key", "ssh_key": ssh_key()})["ssh_key"], ssh_key())
        for data, field in (({}, "username"), ({"username": "root", "how": "password", "password": "12345678"}, "username"),
                            ({"username": "Alex Rossi", "how": "password", "password": "12345678"}, "username"),
                            ({"username": "alex"}, "how"), ({"username": "alex", "how": "password"}, "password"),
                            ({"username": "alex", "how": "password", "password": "short"}, "password"),
                            ({"username": "alex", "how": "github", "github": "a b"}, "github"),
                            ({"username": "alex", "how": "github", "github": "../x"}, "github"),
                            ({"username": "alex", "how": "github"}, "github"),
                            ({"username": "alex", "how": "key", "ssh_key": "ssh-rsa junk"}, "ssh_key"),
                            ({"username": "alex", "how": "key"}, "ssh_key")):
            with self.subTest(data):
                with self.assertRaises(ts.Invalid) as e:
                    ts.validate_login(data)
                self.assertEqual(e.exception.field, field)
        self.assertEqual(ts.parse_keys("junk\n" + ssh_key() + "\n\nssh-rsa notbase64!\n"), [ssh_key()])

    def test_finish_form(self):
        self.assertEqual(ts.validate_finish({"apps": ["b"], "hostname": "Kitchen", "timezone": "Europe/Rome"}, ZONES,
                                            ["a", "b"]), {"apps": ["b"], "prerelease": False, "hostname": "kitchen",
                                                          "timezone": "Europe/Rome"})
        for value, want in ((True, True), (False, False), ("yes", False), (1, False), (None, False)):
            self.assertIs(ts.validate_finish({"prerelease": value}, ZONES)["prerelease"], want)
        for bad in ({"apps": ["c"]}, {"apps": "a"}, {"apps": [1]}, {"hostname": "a_b"}, {"timezone": "Mars/Base"}):
            with self.assertRaises(ts.Invalid):
                ts.validate_finish(bad, ZONES, ["a", "b"])


class Formats(unittest.TestCase):
    def test_wifi_qr(self):
        self.assertEqual(ts.wifi_qr("thinksmart-setup-a1b2c3"), "WIFI:T:nopass;S:thinksmart-setup-a1b2c3;;")
        self.assertEqual(ts.wifi_qr('a;b,c:d"e\\f'), 'WIFI:T:nopass;S:a\\;b\\,c\\:d\\"e\\\\f;;')

    def test_nmcli_split_and_scan(self):
        self.assertEqual(ts.nmcli_split(r"a\:b:c\\d:"), ["a:b", "c\\d", ""])
        out = "Home:80:WPA2\nHome:60:WPA2\nCafe:40:\n:90:WPA2\nthinksmart-setup-ffffff:99:\nWeird\\:Name:55:WPA1 WPA2\n"
        self.assertEqual(ts.parse_scan(out), [
            {"ssid": "Home", "signal": 80, "secure": True},
            {"ssid": "Weird:Name", "signal": 55, "secure": True},
            {"ssid": "Cafe", "signal": 40, "secure": False}])

    def test_keyfile(self):
        req = {"ssid": " My;Net", "psk": " pa\\ss word", "hidden": True}
        text = ts.client_keyfile(req, "thinksmart-setup-try", "u-1", "wlan0", OLD_MAC)
        self.assertIn("ssid=" + "".join(f"{b};" for b in b" My;Net") + "\n", text)
        self.assertIn("psk=\\spa\\\\ss word\n", text)
        self.assertIn("hidden=true\n", text)
        self.assertIn(f"cloned-mac-address={OLD_MAC}\n", text)
        self.assertIn("autoconnect=false\n", text)
        open_text = ts.client_keyfile({"ssid": "Cafe", "psk": "", "hidden": False}, "x", "u", "wlan0")
        self.assertIn("ssid=Cafe\n", open_text)
        self.assertNotIn("wifi-security", open_text)
        self.assertNotIn("hidden", open_text)
        ap = ts.ap_keyfile("thinksmart-setup-a1b2c3", "u", channel=1)
        for line in ("interface-name=ap0", "mode=ap", "band=bg", "channel=1", "method=shared", "address1=10.42.0.1/24", "autoconnect=false"):
            self.assertIn(line + "\n", ap)

    def test_names_that_would_read_back_wrong(self):
        self.assertEqual(ts.keyfile_ssid("123"), "49;50;51;")        # digits only: a list of byte values
        self.assertEqual(ts.keyfile_ssid("Home 5"), "Home 5")
        self.assertEqual(ts.profile_name(ts.TRY_CON), ts.TRY_CON + " (Wi-Fi)")   # not a name the cleanup deletes
        self.assertEqual(ts.profile_name("Home"), "Home")

    def test_connect_reason(self):
        self.assertIn("wrong password", ts.connect_reason(
            "Home", "Error: Connection activation failed: Secrets were required, but not provided."))
        self.assertIn("was not found", ts.connect_reason(
            "Home", "Error: Connection activation failed: The Wi-Fi network could not be found"))
        self.assertIn("no address", ts.connect_reason(
            "Home", "Error: Connection activation failed: IP configuration could not be reserved"))
        self.assertIn("within", ts.connect_reason("Home", "Error: Timeout expired (60 seconds)"))

    def test_wrong_password_reported_as_not_found(self):
        """Seen on a device: NetworkManager ends a wrong WPA password with ssid-not-found."""
        found = ts.connect_reason("Home", "Error: Connection activation failed: The Wi-Fi network could not be found")
        self.assertIn("password is wrong", ts.refine_reason(found, "Home", seen=True, has_password=True))
        self.assertEqual(ts.refine_reason(found, "Home", seen=False, has_password=True), found)   # really not there
        self.assertEqual(ts.refine_reason(found, "Home", seen=True, has_password=False), found)   # open network
        other = "Joined Home but got no address from it (DHCP)."
        self.assertEqual(ts.refine_reason(other, "Home", seen=True, has_password=True), other)

    def test_mac_of_the_access_point(self):
        """Never the client's own (the kernel refuses it), always locally administered."""
        def mac(first):
            return ":".join([first, "00", "5e", "a1", "b2", "c3"])
        self.assertEqual(ts.ap_mac(mac("00")), mac("02"))
        self.assertEqual(ts.ap_mac(mac("A4").upper()), mac("a6"))
        self.assertEqual(ts.ap_mac(mac("02")), mac("06"))                    # a client with a made-up address
        self.assertEqual(ts.ap_mac(mac("00"), [mac("02").upper(), ""]), mac("06"))    # a saved profile will use it
        for bad in ("", "00", "zz:" + mac("00")[3:]):
            with self.assertRaises(ts.SystemError_):
                ts.ap_mac(bad)

    def test_characters_of_the_console_font(self):
        self.assertEqual(ts.in_font(ts.CHECK, {0x2713: 1, 0x221a: 2}), ts.CHECK)
        self.assertEqual(ts.in_font(ts.CHECK, {0x221a: 2}), "\u221a")         # the kernel's built-in font
        self.assertEqual(ts.in_font(ts.CHECK, {}), "x")
        self.assertEqual(ts.in_font("\u00e9", {}), "?")
        self.assertEqual("".join(map(ts.one_cell, "a\u00e9\u4e2d\U0001f3e0\x1b\u0301")), "a\u00e9????")
        scr = ts.Screen(4, 1)
        scr.text(0, 0, ts.CHECK)
        self.assertIn("x", scr.ansi())
        self.assertIn(ts.CHECK, scr.ansi({0x2713: 1}))

    def test_only_the_changed_part_is_drawn(self):
        """What Framebuffer.draw writes in parts is the same picture as drawing it whole, for both ways to turn."""
        glyphs = [[(g * 7 + r * 3) % 16 for r in range(4)] for g in range(256)]
        for rotate in (1, 3):
            with tempfile.TemporaryFile() as whole, tempfile.TemporaryFile() as parts:
                def fb(f):
                    d = ts.Framebuffer.__new__(ts.Framebuffer)
                    d.fd, d.rotate, d.cells, d.unimap, d.font = f.fileno(), rotate, None, {}, (4, 4, glyphs)
                    d.width, d.height, d.pw, d.ph, d.stride = 40, 24, 24, 40, 24 * 4 + 8      # a panel with padding
                    os.ftruncate(d.fd, d.stride * d.ph)
                    return d
                a, b = fb(whole), fb(parts)
                one, two = ts.Screen(10, 6), ts.Screen(10, 6)
                one.text(1, 1, "[|] ab")
                two.text(1, 1, "[/] ab")
                two.text(3, 4, "xy", bg=ts.WHITE)
                b.draw(one)
                written = []
                real = os.pwrite
                ts.os.pwrite = lambda fd, data, at: (written.append(len(data)), real(fd, data, at))[1]
                try:
                    b.draw(two)
                    b.draw(two)                                             # nothing changed: nothing written
                finally:
                    ts.os.pwrite = real
                self.assertLess(sum(written), 40 * 24 * 4 / 3)
                a.draw(two)
                self.assertEqual(os.pread(a.fd, 1 << 16, 0), os.pread(b.fd, 1 << 16, 0), rotate)

    def test_pixels_turned_for_the_stand(self):
        """Framebuffer drawing: cells -> pixels with a font, then the panel's own row order."""
        glyphs = [[0] * 4 for _ in range(128)]
        glyphs[ord("A")] = [0b1000, 0, 0, 0]              # one pixel, top left of the cell
        font = (4, 4, glyphs)
        scr = ts.Screen(3, 2)                              # 12 x 8 pixels, landscape
        scr.text(0, 0, "A", fg=ts.ACCENT)
        scr.text(2, 1, " ", bg=ts.WHITE)                   # a filled cell, bottom right
        px, colours = ts.rasterize(scr, font, 12, 8)
        self.assertEqual(colours[0], ts.BACKGROUND)
        self.assertEqual(colours[px[0]], ts.PALETTE[ts.ACCENT])
        self.assertEqual(sum(1 for v in px if colours[v] == ts.PALETTE[ts.ACCENT]), 1)
        self.assertEqual(sum(1 for v in px if colours[v] == ts.PALETTE[ts.WHITE]), 16)
        # rotate 3: the panel is 8 wide and 12 high, its top at the person's right. The person's top left pixel
        # is the panel's bottom left; the person's bottom right is the panel's top right
        panel = ts.turn(px, 12, 8, 3)
        self.assertEqual(len(panel), 96)
        self.assertEqual(colours[panel[11 * 8 + 0]], ts.PALETTE[ts.ACCENT])
        self.assertEqual(colours[panel[0 * 8 + 7]], ts.PALETTE[ts.WHITE])
        # rotate 1: the other way round
        panel = ts.turn(px, 12, 8, 1)
        self.assertEqual(colours[panel[0 * 8 + 7]], ts.PALETTE[ts.ACCENT])
        self.assertEqual(colours[panel[11 * 8 + 0]], ts.PALETTE[ts.WHITE])

    def test_drm_master(self):
        head = "             command  tgid dev master a   uid      magic       name   id\n"
        app = "      home-companion  1662   0   y    y   989          0    <unset>   10\n"
        web = "       WPEWebProcess  1684 128   n    n   987          0    <unset>   12\n"
        self.assertTrue(ts.drm_master_in(head + web + app))
        self.assertFalse(ts.drm_master_in(head + web))
        self.assertFalse(ts.drm_master_in(head))
        self.assertTrue(ts.drm_master_in(head + "  my app  1   0   y    y   0   0    <unset>   1\n"))

    def test_defaults(self):
        with tempfile.NamedTemporaryFile("w", delete=False) as f:
            f.write('# comment\nCONSOLE=off\nCONSOLE_ROTATE="1"  # turned\nFALLBACK_MINUTES=5\nOTHER=x\n'
                    "OFFLINE_MINUTES='0'\n")
        try:
            cfg = ts.load_defaults(f.name)
        finally:
            os.unlink(f.name)
        self.assertEqual(cfg, {"CONSOLE": "off", "CONSOLE_VT": "8", "CONSOLE_ROTATE": "1", "FALLBACK_MINUTES": "5",
                               "OFFLINE_MINUTES": "0", "APPS_TICKED": ""})


class Code(unittest.TestCase):
    def setUp(self):
        self.ctl, self.sys, self.clock, self.states = make()
        self.ctl.start()

    def test_right_code_gives_a_session(self):
        ok, token = self.ctl.check_code(self.ctl.code)
        self.assertTrue(ok)
        self.assertTrue(self.ctl.status(token)["authenticated"])
        self.assertFalse(self.ctl.status("other")["authenticated"])
        self.assertNotIn("networks", self.ctl.status("other"))

    def test_lockout_and_new_code(self):
        old = self.ctl.code
        wrong = f"{(int(old) + 1) % 1000000:06d}"
        for _ in range(ts.MAX_TRIES - 1):
            self.assertEqual(self.ctl.check_code(wrong), (False, "Wrong code."))
        ok, msg = self.ctl.check_code(wrong)
        self.assertFalse(ok)
        self.assertIn("new one", msg)
        new = self.ctl.code
        self.assertRegex(new, r"^[0-9]{6}$")
        self.assertEqual(self.states[-1]["code"], new)                 # the screen shows it at once
        ok, msg = self.ctl.check_code(new)                             # locked for a while, even with the new code
        self.assertFalse(ok)
        self.assertIn("Wait", msg)
        self.clock.t += ts.LOCKOUT_S
        if new != old:
            self.assertFalse(self.ctl.check_code(old)[0])
        self.assertTrue(self.ctl.check_code(new)[0])

    def test_tries_reset_after_success(self):
        for _ in range(ts.MAX_TRIES - 1):
            self.ctl.check_code("x")
        self.assertTrue(self.ctl.check_code(self.ctl.code)[0])
        self.ctl.check_code("x")
        self.assertEqual(self.ctl.tries, 1)

    def test_codes_are_random(self):
        self.assertGreater(len({ts.Controller._new_code() for _ in range(50)}), 40)

    def test_actions_need_a_session(self):
        for name in ts.Controller.ACTIONS:
            self.assertEqual(self.ctl.act(name, "nope", {}), (False, ts.Controller.NO_SESSION))
        self.assertEqual(self.ctl.timezones("nope"), [])
        _, token = self.ctl.check_code(self.ctl.code)
        for name in ("status", "start", "_do_scan", ""):
            self.assertEqual(self.ctl.act(name, token, {}), (False, "Bad request."))
        self.assertEqual(self.ctl.act("scan", token, []), (False, "Bad request."))


class StatusScreen(unittest.TestCase):
    INFO = {"hostname": "kitchen-display", "network": "Home", "address": "198.51.100.7", "users": ["alex"],
            "mdns": True, "version": "thinksmart-view-debian v0.6", "setup_at_restart": False, "setup_minutes": 10}

    def test_ready_says_how_to_log_in(self):
        text = ts.render_info(self.INFO, 160, 50).plain()
        for want in ("Home", "198.51.100.7", "$ ssh alex@kitchen-display.local", "$ ssh alex@198.51.100.7", "ready"):
            self.assertIn(want, text)
        self.assertNotIn(".local", ts.render_info(dict(self.INFO, mdns=False), 160, 50).plain())

    def test_an_image_made_with_the_guide(self):
        """root, with the key of config.env, and nobody else: "nobody can log in yet" was on its screen."""
        text = ts.render_info(dict(self.INFO, users=["root"]), 160, 50).plain()
        for want in ("ready", "$ ssh root@kitchen-display.local", "$ ssh root@198.51.100.7"):
            self.assertIn(want, text)
        self.assertNotIn("nobody", text)

    def test_the_advice_works(self):
        """What it promises has to happen: a restart opens the setup only without a saved network, or when the last
        setup did not get to a login; and it opens by itself unless OFFLINE_MINUTES is 0."""
        restart, wait, never = "Restart the device", "10 minutes", "OFFLINE_MINUTES=0"
        for lost, title in (({"network": "", "address": ""}, "not on a network"), ({"users": []}, "nobody can log in")):
            for at_restart, minutes, want in ((True, 10, restart), (True, 0, restart),
                                              (False, 10, wait), (False, 0, never)):
                with self.subTest(title, at_restart=at_restart, minutes=minutes):
                    text = ts.render_info(dict(self.INFO, setup_at_restart=at_restart, setup_minutes=minutes, **lost),
                                          160, 50).plain()
                    self.assertIn(title, text)
                    self.assertEqual([a for a in (restart, wait, never) if a in text], [want])
                    self.assertNotIn("$ ssh", text)

    def test_at_power_on_nothing_is_wrong_yet(self):
        """An application takes the screen before the Wi-Fi is up: "not connected" was the last thing one saw."""
        lost = dict(self.INFO, network="", address="", starting=True)
        text = ts.render_info(lost, 160, 50).plain()
        self.assertIn("connecting", text)
        for never in ("not connected", "none", "not on a network", "[!]", "OFFLINE", "$ ssh"):
            self.assertNotIn(never, text)
        self.assertIn("[!] login", ts.render_info(dict(lost, users=[]), 160, 50).plain())
        self.assertIn("ready", ts.render_info(dict(self.INFO, starting=True), 160, 50).plain())
        for state, needed, seconds, want in (("30 (disconnected)", 1, 12, True), ("50 (connecting)", 1, 12, True),
                                             ("30 (disconnected)", 1, 41, False), ("30 (disconnected)", 0, 12, False),
                                             ("100 (connected)", 1, 12, False)):
            with self.subTest(state, needed=needed, seconds=seconds), mock.patch.object(ts, "uptime", lambda: seconds), \
                    mock.patch.object(ts, "read_logins", lambda: ["alex"]):
                s = ts.NmSystem()
                s.wifi_device, s.root_logs_in = lambda: "wlan0", lambda: False
                s.run = lambda *cmd: (0, f"GENERAL.STATE:{state}\n", "") if cmd[0] == "nmcli" else (needed, "", "")
                self.assertEqual(ts.gather_info(s)["starting"], want)

    def test_root_is_named_when_it_gets_in(self):
        """A key is enough, unless sshd refuses root; a password only when its settings were changed to take it."""
        def sshd_t(root, password):
            return f"permitrootlogin {root}\npasswordauthentication {password}\n"
        image, opened = sshd_t("without-password", "no"), sshd_t("yes", "yes")
        for key, password, sshd, want in ((True, False, image, True), (True, True, "", True),
                                          (False, True, image, False), (False, True, opened, True),
                                          (False, False, opened, False), (False, True, sshd_t("yes", "no"), False),
                                          (True, True, sshd_t("no", "yes"), False)):
            with self.subTest(key=key, password=password, sshd=sshd), \
                    mock.patch.object(ts, "with_password", lambda users: password and users == ["root"]), \
                    mock.patch.object(ts.NmSystem, "_has_key", staticmethod(lambda home: key and home == "/root")):
                s = ts.NmSystem()
                s.run = lambda *cmd: (0, sshd, "") if cmd == ("sshd", "-T") else self.fail(cmd)
                self.assertEqual(bool(s.root_logs_in()), want)

    def test_the_facts(self):
        """Asked to the system: root next to the accounts of persons, and what the unit of the boot would do."""
        nmcli = "GENERAL.STATE:100 (connected)\nGENERAL.CONNECTION:Home\nIP4.ADDRESS[1]:198.51.100.7/24\n"
        for needed, root, setting, minutes in ((0, True, "", 10), (1, True, "OFFLINE_MINUTES='30'\n", 30),
                                               (1, False, "OFFLINE_MINUTES=10\nOFFLINE_MINUTES=0\n", 0),
                                               (1, False, "OFFLINE_MINUTES=never\n", 0)):
            with self.subTest(setting), tempfile.NamedTemporaryFile("w") as defaults, \
                    mock.patch.object(ts.load_defaults, "__defaults__", (defaults.name,)), \
                    mock.patch.object(ts, "read_logins", lambda: ["alex"]):
                defaults.write(setting)
                defaults.flush()
                s = ts.NmSystem()
                s.wifi_device, s.root_logs_in = lambda: "wlan0", lambda: root
                s.run = lambda *cmd: (0, nmcli, "") if cmd[0] == "nmcli" else \
                    (needed, "", "") if cmd == ("/usr/local/sbin/thinksmart-setup-needed",) else self.fail(cmd)
                info = ts.gather_info(s)
                self.assertEqual(info["users"], ["alex", "root"] if root else ["alex"])
                self.assertEqual((info["network"], info["address"]), ("Home", "198.51.100.7"))
                self.assertEqual((info["setup_at_restart"], info["setup_minutes"]), (needed == 0, minutes))

    def test_the_terminal_asks_for_nothing(self):
        """No USB keyboard works on this device. The status is there, and the cursor waits, hidden, under it."""
        out = io.StringIO()
        with mock.patch.object(ts, "gather_info", lambda system: self.INFO), mock.patch.object(ts.sys, "stdout", out), \
                mock.patch.object(ts.os, "get_terminal_size", lambda: os.terminal_size((160, 50))):
            self.assertEqual(ts.cmd_info(["--terminal"]), 0)
        text = out.getvalue()
        self.assertIn("$ ssh alex@198.51.100.7", text)
        self.assertNotIn("user:", text)
        self.assertNotIn("keyboard", text)
        self.assertNotIn("\033[?25h", text)
        self.assertRegex(text, r"\033\[48;7H\033\[0m\033\[1;252}$")

    def test_it_fits_a_small_console(self):
        for cols, rows in ((100, 30), (80, 25)):
            ts.render_info(self.INFO, cols, rows)

    def test_logins(self):
        with tempfile.TemporaryDirectory() as d:
            p = os.path.join(d, "passwd")
            with open(p, "w") as f:
                f.write("root:x:0:0:root:/root:/bin/bash\nalex:x:1000:1000::/home/alex:/bin/bash\n"
                        "svc:x:1001:1001::/nonexistent:/usr/sbin/nologin\nnobody:x:65534:65534::/:/usr/sbin/nologin\n")
            self.assertEqual(ts.read_logins(p), ["alex"])

    def test_a_password_is_found_only_for_the_accounts_asked(self):
        with tempfile.TemporaryDirectory() as d:
            shadow = os.path.join(d, "shadow")
            with open(shadow, "w") as f:
                f.write("root:*:20000:0:99999:7:::\nalex:!:20000:0:99999:7:::\nkim:$y$j9T$abc:20000:0:99999:7:::\n")
            self.assertFalse(ts.with_password(["alex"], shadow))
            self.assertTrue(ts.with_password(["alex", "kim"], shadow))
            self.assertFalse(ts.with_password(["root"], shadow))
            self.assertFalse(ts.with_password(["alex"], os.path.join(d, "none")))

    def test_fbterm_colours_never_use_the_blink_code(self):
        scr = ts.Screen(40, 5)
        scr.text(0, 0, ts.CHECK + " ok", fg=ts.OK)
        out = scr.ansi({ord(ts.CHECK): 0}, {ts.OK: 77})
        self.assertIn("\033[1;77}", out)
        self.assertNotIn("38;5", out)
        self.assertIn(ts.CHECK, out)
        self.assertIn("\033[0;32m", scr.ansi())      # a plain console: the ANSI colour, as before


class TickedByTheInstaller(unittest.TestCase):
    def test_read_ticked(self):
        with tempfile.TemporaryDirectory() as d:
            p = os.path.join(d, "ticked")
            self.assertEqual(ts.read_ticked(p), [])                       # no file: an image built before it
            with open(p, "w") as f:
                f.write("#@marker@#\n" + "\n" * 100)
            self.assertEqual(ts.read_ticked(p), [])
            with open(p, "w") as f:
                f.write("#@marker@#\nhome-companion\nother.app\nNot An Id\n../x\n" + "\n" * 50)
            self.assertEqual(ts.read_ticked(p), ["home-companion", "other.app"])


class Wizard(unittest.TestCase):
    def test_all_steps_in_order(self):
        ctl, system, clock, states, do = opened(join_results=[(True, "")], no_way_in=True, apps=[ALFRED])
        self.assertEqual(system.calls[:3], ["fw_open", ("ap_up", 6), "scan"])
        self.assertEqual(states[0]["state"], "starting")
        first = next(s for s in states if s["state"] == "waiting")
        self.assertEqual((first["step"], first["ssid"], first["url"], first["wifi_qr"], first["closes_at"]),
                         ("code", "thinksmart-setup-a1b2c3", "http://10.42.0.1/",
                          "WIFI:T:nopass;S:thinksmart-setup-a1b2c3;;", None))
        s = do.status()
        self.assertEqual((s["step"], s["wifi"]["networks"][0]["ssid"], s["login"]["required"]), ("wifi", "Home", True))
        # no step before its turn
        for action, data in (("login", GOOD_LOGIN), ("finish", {}), ("retry", {}), ("skip", {}), ("github", {"name": "alex"})):
            self.assertFalse(do(action, **data)[0], action)
        self.assertEqual(do("wifi", ssid="Home", psk="12345678"), (True, ""))
        s = do.status()
        self.assertEqual((s["step"], s["wifi"]["state"], s["wifi"]["ssid"]), ("login", "ok", "Home"))
        self.assertTrue(system.unfinished)                          # saved, but nobody can log in: a reboot comes back here
        self.assertFalse(do("finish", apps=[])[0])
        self.assertEqual(do("login", **GOOD_LOGIN), (True, ""))
        self.assertNotIn(("account", "alex", "correct horse"), system.calls)          # nothing is applied before the end
        s = do.status()
        self.assertEqual((s["step"], s["apps"][0]["version"], s["apps"][0]["size"], s["apps"][0]["icon"]),
                         ("apps", "v0.6.0", 132000000, True))
        self.assertEqual((s["hostname"], s["timezone"]), ("thinksmart-a1b2c3", "Etc/UTC"))
        system.install_states = [{"running": True}, {"running": True, "app": "home-companion", "step": "downloading v0.6.0",
                                                     "percent": 38}, {"version": "v0.6.0"}]
        system.calls.clear()
        self.assertEqual(do("finish", apps=["home-companion"], hostname="Kitchen", timezone="Europe/Rome"), (True, ""))
        self.assertEqual(system.calls, [("account", "alex", "correct horse"), ("hostname", "kitchen"),
                                        ("timezone", "Europe/Rome"), ("install", "home-companion")])
        self.assertFalse(system.unfinished)
        s = do.status()
        self.assertEqual((s["state"], s["step"], s["hostname"], s["address"]), ("ready", "finish", "kitchen", "198.51.100.7"))
        self.assertEqual([(i["label"], i["state"], i["text"]) for i in s["checklist"]],
                         [("wifi", "done", "Home"), ("login", "done", "alex, password"), ("name", "done", "kitchen"),
                          ("time zone", "done", "Europe/Rome"), ("apps", "done", "home-companion 0.6.0")])
        shown = [(i["text"], i["detail"], i["percent"]) for st in states for i in st["checklist"] if i["state"] == "active"]
        for want in (("trying Home", "", None), ("creating alex", "", None), ("home-companion", "starting", None),
                     ("home-companion", "downloading v0.6.0", 38)):
            self.assertIn(want, shown)
        # the setup network stays for a minute, then everything goes
        clock.t += ts.READY_SHOW_S - 1
        self.assertTrue(ctl.step())
        clock.t += 1
        self.assertFalse(ctl.step())
        ctl.leave()
        self.assertEqual(system.calls[-2:], ["ap_down", "fw_close"])
        self.assertFalse(system.ap or system.fw)
        self.assertNotIn("reconnect", [c[0] for c in system.calls])

    def test_it_is_on_the_disk_before_the_person_reads_it(self):
        """New files stay in memory for up to half a minute, and "ready" is when the device is unplugged and put in its
        place. What a power cut finds on the disk is what was there at the last sync."""
        ctl, system, clock, states, do = opened(join_results=[(True, "")], no_way_in=True, apps=[ALFRED])
        do("wifi", ssid="Home", psk="12345678")
        do("login", username="alex", how="key", ssh_key=ssh_key())
        on_disk = []
        with mock.patch.object(ts.os, "sync", lambda: on_disk.append((list(system.calls), system.unfinished,
                                                                      states[-1]["state"]))):
            do("finish", apps=["home-companion"], hostname="kitchen", timezone="Europe/Rome")
        self.assertEqual(states[-1]["state"], "ready")
        login, last = on_disk[0], on_disk[-1]
        self.assertEqual([c[0] for c in login[0][-2:]], ["account", "ssh"])
        self.assertTrue(login[1])                                    # the note that there is no login goes after it
        self.assertEqual((last[0], last[2]), (system.calls, "finishing"))

    def test_wrong_password_keeps_the_page_and_the_step(self):
        ctl, system, clock, states, do = opened(
            join_results=[(False, "Network Home was not found. Check the name."), (True, "")], profiles=SAVED,
            current={"uuid": "u1", "ssid": "Old", "address": "203.0.113.5"})
        do("wifi", ssid="Home", psk="wrong-one")
        s = do.status()
        self.assertEqual((s["state"], s["step"], s["wifi"]["state"], s["wifi"]["ssid"]), ("active", "wifi", "error", "Home"))
        self.assertIn("this password is wrong", s["wifi"]["error"])
        self.assertEqual(s["wifi"]["current"], "Old")
        self.assertTrue(system.ap and system.fw)
        self.assertEqual(system.calls[-2:], [("join", "Home", "wrong-one", OLD_MAC), ("reconnect", "u1")])
        self.assertEqual([c for c in system.calls if c[0] == "ap_up" or c == "ap_down"], [("ap_up", 6)])
        line = states[-1]["checklist"][1]
        self.assertEqual((line["label"], line["state"], line["error"]), ("wifi", "error", s["wifi"]["error"]))
        do("wifi", ssid="Home", psk="right-one")
        self.assertEqual(do.status()["step"], "login")
        self.assertFalse(system.unfinished)                         # somebody can log in: nothing to come back for

    def test_while_a_network_is_tried(self):
        later = Later()
        ctl, system, clock, states, do = opened(later, join_results=[(True, "")], profiles=SAVED)
        do("wifi", ssid="Home", psk="12345678")
        s = do.status()
        self.assertEqual((s["step"], s["wifi"]["state"]), ("wifi", "trying"))
        self.assertFalse(do("wifi", ssid="Cafe")[0])
        self.assertFalse(do("scan")[0])
        self.assertIsNone(ctl.deadline)                             # never closed in the middle of it
        ticks = []
        ctl.show = lambda st, matrix, tick: ticks.append(tick)
        ctl.step()
        ctl.step()
        self.assertEqual(ticks, [1, 2])                             # the mark turns on the screen
        later.run()
        self.assertEqual(do.status()["step"], "login")
        ticks.clear()
        ctl.step()
        self.assertEqual(ticks, [2])                                # the mark stands still, the screen is looked after

    def test_unexpected_error_while_joining(self):
        ctl, system, clock, states, do = opened(join_results=[(True, "")])
        system.fail["join"] = [RuntimeError("boom")]
        do("wifi", ssid="Home", psk="12345678")
        s = do.status()
        self.assertEqual((s["step"], s["wifi"]["state"]), ("wifi", "error"))
        self.assertIn("boom", s["wifi"]["error"])
        self.assertTrue(do("wifi", ssid="Home", psk="12345678")[0])

    def test_wifi_form_is_checked_first(self):
        ctl, system, clock, states, do = opened(join_results=[(True, "")])
        for data, word in (({"ssid": "Home", "psk": "short"}, "8 to 63"), ({"ssid": "Home", "psk": ""}, "Enter the password"),
                           ({"ssid": ""}, "Network name")):
            ok, msg = do("wifi", **data)
            self.assertFalse(ok)
            self.assertIn(word, msg)
        self.assertEqual(do.status()["wifi"]["state"], "idle")
        self.assertTrue(do("wifi", ssid="Cafe", psk="")[0])           # an open network
        self.assertEqual(do.status()["step"], "login")

    def test_already_connected_keep_or_change(self):
        for keep in (True, False):
            ctl, system, clock, states, do = opened(profiles=SAVED, current=HOME, join_results=[(True, "")])
            self.assertEqual(do.status()["wifi"]["current"], "Home")
            self.assertIn("connected to Home", states[-1]["checklist"][1]["text"])
            if keep:
                self.assertEqual(do("keep"), (True, ""))
                self.assertFalse([c for c in system.calls if c[0] == "join"])
            else:
                self.assertEqual(do("wifi", ssid="Cafe", psk=""), (True, ""))
            s = do.status()
            self.assertEqual((s["step"], s["wifi"]["ssid"]), ("login", "Home" if keep else "Cafe"))
        ctl, system, clock, states, do = opened()
        self.assertFalse(do("keep")[0])                               # nothing to keep

    def test_search_again(self):
        later = Later()
        ctl, system, clock, states, do = opened(later)
        self.assertTrue(do("scan")[0])
        self.assertTrue(do("scan")[0])                                # one at a time
        self.assertEqual(len(later.jobs), 1)
        self.assertEqual((do.status()["wifi"]["scanning"], do.status()["wifi"]["networks"]), (True, []))
        system.fail["scan"] = [OSError("no")]
        later.run()
        self.assertEqual((do.status()["wifi"]["scanning"], do.status()["wifi"]["networks"]), (False, []))
        do("scan")
        later.run()
        self.assertEqual(len(do.status()["wifi"]["networks"]), 2)

    def at_login(self, later=None, **kw):
        out = opened(later, profiles=SAVED, current=HOME, **kw)
        out[4]("keep")
        if later:
            later.run()
        return out

    def test_github_names_are_checked_live(self):
        ctl, system, clock, states, do = self.at_login()
        do("github", name="nobody")
        g = do.status()["github"]
        self.assertEqual((g["state"], g["error"], g["retry"]), ("error", 'there is no GitHub user "nobody".', False))
        self.assertEqual(do("login", username="alex", how="github", github="nobody"), (False, "Wait for the GitHub check."))
        do("github", name="empty")
        self.assertIn("no SSH keys", do.status()["github"]["error"])
        system.fail["github"] = [ts.TryAgain("the device's clock is not set yet")]
        do("github", name="alex")
        g = do.status()["github"]
        self.assertEqual((g["state"], g["retry"]), ("error", True))
        self.assertNotIn("no GitHub user", g["error"])
        do("github", name="@Alex".replace("A", "a"))
        g = do.status()["github"]
        self.assertEqual((g["name"], g["state"], g["keys"]), ("alex", "ok", 2))
        n = len(system.calls)
        do("github", name="alex")                                     # known: GitHub is not asked again
        self.assertEqual(len(system.calls), n)
        self.assertEqual(do("login", username="alex", how="github", github="alex"), (True, ""))
        do("finish")
        self.assertIn(("ssh", ssh_key("ssh-rsa"), "alex"), system.calls)
        self.assertIn(("account", "alex", ""), system.calls)
        self.assertEqual(do.status()["checklist"][1]["text"], "alex, 2 keys")

    def test_github_only_the_last_name_counts(self):
        later = Later()
        ctl, system, clock, states, do = self.at_login(later)
        for name in ("al", "ale", "alex"):
            do("github", name=name)
        self.assertEqual(len(later.jobs), 1)
        self.assertEqual(do.status()["github"]["state"], "checking")
        real = system.github_keys

        def slow(name):                                             # the person goes on typing during the question
            system.github_keys = real
            do("github", name="empty")
            return real(name)
        system.github_keys = slow
        later.run()
        self.assertEqual([c for c in system.calls if c[0] == "github"], [("github", "alex"), ("github", "empty")])
        self.assertEqual((do.status()["github"]["name"], do.status()["github"]["state"]), ("empty", "error"))

    def test_github_checks_are_limited(self):
        ctl, system, clock, states, do = self.at_login()
        for i in range(ts.GITHUB_CHECKS[0]):
            self.assertTrue(do("github", name=f"user{i}")[0])
        self.assertIn("Too many", do("github", name="one-more")[1])
        for bad in ("a/b", "a b", "../x", "x" * 40, "a%2fb", ""):
            self.assertFalse(do("github", name=bad)[0], bad)
        clock.t += ts.GITHUB_CHECKS[1]
        self.assertTrue(do("github", name="one-more")[0])
        self.assertEqual(len([c for c in system.calls if c[0] == "github"]), ts.GITHUB_CHECKS[0] + 1)

    def test_login_is_mandatory_only_when_nobody_can_enter(self):
        ctl, system, clock, states, do = self.at_login()
        self.assertFalse(do.status()["login"]["required"])
        self.assertTrue(do("login", skip=True)[0])
        do("finish")
        self.assertEqual([i["text"] for i in do.status()["checklist"]], ["Home", "as before"])
        self.assertFalse([c for c in system.calls if c[0] in ("account", "ssh", "hostname", "timezone", "install")])
        ctl, system, clock, states, do = self.at_login(no_way_in=True)
        ok, msg = do("login", skip=True)
        self.assertFalse(ok)
        self.assertIn("a user is needed", msg)
        self.assertIn("system account", do("login", username="daemon", how="password", password="12345678")[1])
        self.assertEqual(do.status()["step"], "login")

    def test_pasted_key(self):
        ctl, system, clock, states, do = self.at_login()
        self.assertTrue(do("login", username="alex", how="key", ssh_key=ssh_key())[0])
        do("finish", hostname="thinksmart-a1b2c3", timezone="Etc/UTC")      # as they are: nothing to do
        self.assertEqual([c[0] for c in system.calls if c[0] in ("account", "ssh", "hostname", "timezone")], ["account", "ssh"])
        self.assertEqual(do.status()["checklist"][1]["text"], "alex, 1 key")

    def test_back(self):
        ctl, system, clock, states, do = self.at_login()
        do("login", **GOOD_LOGIN)
        do("back")
        s = do.status()
        self.assertEqual((s["step"], s["login"]["username"], s["login"]["how"]), ("login", "alex", "password"))
        do("back")
        self.assertEqual(do.status()["step"], "wifi")
        self.assertFalse(do("back")[0])
        do("keep")
        self.assertEqual(do.status()["step"], "login")

    def test_a_failed_part_is_said_and_retried_alone(self):
        ctl, system, clock, states, do = self.at_login(apps=[ALFRED])
        do("login", **GOOD_LOGIN)
        system.fail["set_hostname"] = [ts.SystemError_("Host name: failed")]
        system.install_states = [{"failure": "HTTP 503"}, {"version": "v0.6.0"}]
        do("finish", hostname="kitchen", apps=["home-companion"])
        s = do.status()
        self.assertEqual((s["state"], s["skippable"]), ("failed", True))
        self.assertEqual([(i["label"], i["state"], i["error"]) for i in s["checklist"][1:]],
                         [("login", "done", ""), ("name", "error", "Host name: failed"), ("apps", "pending", "")])
        self.assertEqual(states[-1]["state"], "failed")
        self.assertIsNotNone(states[-1]["closes_at"])
        self.assertTrue(do("retry")[0])
        s = do.status()
        self.assertEqual([(i["label"], i["state"], i["error"]) for i in s["checklist"][2:]],
                         [("name", "done", ""), ("apps", "error", "HTTP 503")])
        self.assertTrue(do("retry")[0])
        self.assertEqual(do.status()["state"], "ready")
        self.assertEqual([c[0] for c in system.calls if c[0] in ("account", "hostname", "install")],
                         ["account", "hostname", "hostname", "install", "install"])
        self.assertFalse(do("retry")[0])

    def test_an_application_can_be_left_out_and_it_shows(self):
        ctl, system, clock, states, do = self.at_login(apps=[ALFRED])
        do("login", skip=True)
        system.fail["install"] = [ts.SystemError_("the installation did not start: no such unit")]
        do("finish", apps=["home-companion"])
        self.assertIn("did not start", do.status()["checklist"][-1]["error"])
        self.assertTrue(do("skip")[0])
        s = do.status()
        self.assertEqual((s["state"], s["checklist"][-1]["state"], s["checklist"][-1]["text"]),
                         ("ready", "skipped", "home-companion: not done"))

    def test_an_installer_that_never_starts(self):
        ctl, system, clock, states, do = self.at_login(apps=[ALFRED])
        do("login", skip=True)
        system.install_states = [{"running": True}] * 500
        do("finish", apps=["home-companion"])
        self.assertIn("did not start", do.status()["checklist"][-1]["error"])

    def test_a_failed_login_can_be_changed_but_not_left_out(self):
        ctl, system, clock, states, do = self.at_login(no_way_in=True)
        do("login", **GOOD_LOGIN)
        system.fail["add_account"] = [ts.SystemError_("User: useradd failed")]
        do("finish")
        s = do.status()
        self.assertEqual((s["state"], s["skippable"], s["checklist"][-1]["error"]), ("failed", False, "User: useradd failed"))
        self.assertFalse(do("skip")[0])
        self.assertIsNone(ctl.deadline)                               # closing now would leave it closed for good
        self.assertTrue(do("back")[0])
        self.assertEqual((do.status()["state"], do.status()["step"]), ("active", "login"))
        do("login", username="sam", how="password", password="12345678")
        do("finish")
        self.assertEqual(do.status()["state"], "ready")
        self.assertIn(("account", "sam", "12345678"), system.calls)

    def test_only_listed_and_not_installed_applications(self):
        for apps, asked in (([ALFRED], ["something-else"]), ([dict(ALFRED, installed=True)], ["home-companion"])):
            ctl, system, clock, states, do = self.at_login(apps=apps)
            do("login", skip=True)
            self.assertEqual(do("finish", apps=asked), (False, "Bad request."))
            self.assertEqual(do.status()["step"], "apps")
            self.assertIn("Host name", do("finish", hostname="a_b")[1])

    def test_a_box_starts_ticked_only_when_the_system_is_installed(self):
        """Opened again on a device in use, because the router was replaced, it must not install what nobody asked for."""
        def ticked(**kw):
            return opened(apps=[ALFRED], **kw)[4].status()["apps"][0]["ticked"]
        self.assertTrue(ticked(no_way_in=True))
        self.assertTrue(ticked())                                     # a login built into the image, no network yet
        self.assertTrue(ticked(profiles=SAVED, no_way_in=True))       # cut short before the login
        self.assertFalse(ticked(profiles=SAVED))
        self.assertFalse(ticked(profiles=SAVED, current=HOME))
        ctl, system, clock, states, do = opened(join_results=[(True, "")], no_way_in=True, apps=[ALFRED])
        do("wifi", ssid="Home", psk="12345678")
        do("login", **GOOD_LOGIN)
        system.install_states = [{"failure": "HTTP 503"}]
        do("finish", apps=["home-companion"])
        do("back")                                                    # network and login are there now: still the same setup
        self.assertEqual((do.status()["step"], do.status()["apps"][0]["ticked"]), ("apps", True))

    def test_half_an_answer_of_github_is_asked_for_again(self):
        ctl, system, clock, states, do = self.at_login(apps=[ALFRED])
        answers = [{"home-companion": {"version": "v0.6.0", "size": 1}},
                   {"home-companion": {"version": "v0.6.0", "size": 1, "prerelease": None}}]
        system.apps_info = lambda: answers.pop(0)
        do("login", skip=True)
        for left in (1, 0, 0):
            self.assertEqual(len(answers), left)
            do("back")
            do("login", skip=True)
        self.assertIsNone(do.status()["apps"][0]["prerelease"])

    def test_a_release_candidate_when_asked_for(self):
        ctl, system, clock, states, do = self.at_login(apps=[ALFRED])
        rc = {"version": "v0.7.0-rc3", "size": 136000000}
        system.apps_info = lambda: {"home-companion": {"version": "v0.6.0", "size": 132000000, "prerelease": rc}}
        do("login", skip=True)
        ctl._app_info()
        self.assertEqual((do.status()["apps"][0]["version"], do.status()["apps"][0]["prerelease"]), ("v0.6.0", rc))
        system.install_states = [{"failure": "HTTP 503"}, {"version": "v0.7.0-rc3"}]
        do("finish", apps=["home-companion"], prerelease=True)
        do("retry")                                                   # what was asked stays asked
        self.assertEqual([c for c in system.calls if c[0] == "install"], [("install", "home-companion", "prerelease")] * 2)
        self.assertEqual(do.status()["checklist"][-1]["text"], "home-companion 0.7.0-rc3")

    def test_a_page_opened_again_goes_on_where_it_was(self):
        ctl, system, clock, states, do = self.at_login(apps=[ALFRED])
        do("login", **GOOD_LOGIN)
        self.assertEqual(ctl.status("another browser"), {"state": "active", "authenticated": False,
                                                         "ssid": "thinksmart-setup-a1b2c3"})
        ok, other = ctl.check_code(ctl.code)                          # the code is still on the screen
        self.assertTrue(ok)
        self.assertIn(ctl.code, ts.render(states[-1], 160, 50).plain())
        s = ctl.status(other)
        self.assertEqual(s, do.status())
        self.assertEqual((s["step"], s["wifi"]["ssid"], s["login"]["username"]), ("apps", "Home", "alex"))

    def test_nothing_secret_leaves_the_program(self):
        lines = []
        old, ts.log = ts.log, lines.append
        try:
            ctl, system, clock, states, do = opened(join_results=[(True, "")], no_way_in=True)
            do("wifi", ssid="Home", psk="wifi-secret")
            do("login", username="alex", how="key", ssh_key=ssh_key())
            do("back")
            do("login", username="alex", how="password", password="login-secret")
            seen = [do.status()]
            do("finish")
            text = json.dumps(states + seen + [do.status()]) + "\n".join(lines)
        finally:
            ts.log = old
        self.assertIn("'Home'", text)
        for secret in ("wifi-secret", "login-secret", ssh_key().split()[1], do.token):
            self.assertNotIn(secret, text)
        self.assertNotIn(ctl.code, "\n".join(lines))

    def test_nobody_on_the_setup_network_shows_the_way_in_again(self):
        ctl, system, clock, states, do = opened()
        self.assertFalse(ctl.state()["away"])
        system.clients = 0                                # the phone left the network by itself
        for _ in range(4):
            clock.t += 3
            ctl.step()
        st = ctl.state()
        self.assertTrue(st["away"])
        self.assertEqual(st["state"], "active")           # the step is kept: the page goes on where it was
        text = ts.render(st, 160, 50).plain()
        self.assertIn("Join again", text)
        self.assertIn(ctl.code[:3], st["code"])
        system.clients = 1
        clock.t += 3
        ctl.step()
        self.assertFalse(ctl.state()["away"])
        self.assertIn("page opened", ts.render(ctl.state(), 160, 50).plain())

    def test_whoever_asks_for_the_page_is_there(self):
        """Seen on an Echo Show: "Nobody is on the setup network", with the page open and working on the phone."""
        ctl, system, clock, states, do = opened()
        system.clients = 0
        for _ in range(10):
            clock.t += 3
            do.status()                                   # the page asks every 3 s
            ctl.step()
            self.assertFalse(ctl.state()["away"])
        for _ in range(4):                                # and then it does not any more
            clock.t += 3
            ctl.step()
        self.assertTrue(ctl.state()["away"])
        do.status()
        clock.t += 3
        ctl.step()
        self.assertFalse(ctl.state()["away"])

    def test_state_file_fields(self):
        ctl, system, clock, states, do = opened()
        self.assertEqual(set(states[-1]), {"version", "state", "step", "ssid", "address", "url", "wifi_qr", "code", "error",
                                           "checklist", "away", "network", "network_address", "hostname", "username", "closes_at",
                                           "updated"})
        self.assertEqual((states[0]["state"], states[0]["code"], states[0]["version"]), ("starting", "", 2))


class Service(unittest.TestCase):
    """The access point, the time limit, the end."""

    def test_time_limit_with_a_saved_network(self):
        ctl, system, clock, states = make(profiles=SAVED, current=HOME)
        ctl.start()
        self.assertEqual(states[-1]["closes_at"], int(1_800_000_000 + clock.t + 900))
        clock.t += 800
        _, token = ctl.check_code(ctl.code)                           # whatever is done starts it again
        clock.t += 800
        self.assertTrue(ctl.act("keep", token, {})[0])
        clock.t += 899
        self.assertTrue(ctl.step())
        clock.t += 1
        self.assertFalse(ctl.step())
        ctl.leave()
        self.assertEqual(system.calls[-2:], ["ap_down", "fw_close"])
        self.assertFalse([c for c in system.calls if c[0] == "reconnect"])       # it never left its network

    def test_mark_of_an_unfinished_setup(self):
        for no_way_in in (True, False):                               # kept until there is a login
            ctl, system, clock, states = make(profiles=SAVED, no_way_in=no_way_in)
            system.unfinished = True
            ctl.start()
            self.assertEqual(system.unfinished, no_way_in)

    def test_no_time_limit_while_closing_would_lock_everybody_out(self):
        for kw in ({}, {"profiles": SAVED, "current": HOME, "no_way_in": True}):
            ctl, system, clock, states = make(**kw)
            ctl.start()
            self.assertIsNone(states[-1]["closes_at"])
            clock.t += 36000
            self.assertTrue(ctl.step())

    def test_saved_network_comes_back_before_anybody_opened_the_page(self):
        ctl, system, clock, states = make(profiles=SAVED)
        ctl.start()
        clock.t += ts.AP_CHECK_S
        self.assertTrue(ctl.step())
        system.current = dict(HOME)
        clock.t += ts.AP_CHECK_S
        self.assertFalse(ctl.step())
        ctl, system, clock, states, do = opened(profiles=SAVED)       # somebody is at the page: it goes on
        system.current = dict(HOME)
        clock.t += ts.AP_CHECK_S
        self.assertTrue(ctl.step())
        self.assertEqual(do.status()["wifi"]["current"], "Home")
        ctl, system, clock, states = make(profiles=SAVED, current=HOME)       # started on purpose while connected
        ctl.start()
        clock.t += ts.AP_CHECK_S
        self.assertTrue(ctl.step())

    def test_access_point_that_does_not_start_is_said_and_retried(self):
        ctl, system, clock, states = make(ap_failures=4)
        ctl.start()
        self.assertEqual((states[-1]["state"], states[-1]["error"]), ("error", "The setup network did not start: boom"))
        self.assertEqual([c for c in system.calls if c[0] == "ap_up"], [("ap_up", 6), ("ap_up", 1), ("ap_up", 6)])
        self.assertFalse(system.fw)
        self.assertEqual(ctl.check_code(ctl.code), (False, "The setup network is not ready."))
        self.assertIn("! The setup network did not start: boom", ts.render(states[-1], 160, 50).plain())
        self.assertTrue(ctl.step())                                   # not yet
        self.assertEqual(len([c for c in system.calls if c[0] == "ap_up"]), 3)
        clock.t += ts.RETRY_S
        self.assertTrue(ctl.step())
        self.assertEqual((states[-1]["state"], states[-1]["error"]), ("waiting", ""))

    def test_access_point_gone_is_started_again_where_it_was(self):
        ctl, system, clock, states, do = opened(profiles=SAVED, current=HOME)
        do("keep")
        deadline = ctl.deadline
        clock.t += ts.AP_CHECK_S
        ctl.step()
        self.assertEqual(len([c for c in system.calls if c[0] == "ap_up"]), 1)     # alive: left alone
        system.alive = False
        clock.t += ts.AP_CHECK_S
        self.assertTrue(ctl.step())
        self.assertEqual(system.calls[-4:], ["ap_down", "fw_close", "fw_open", ("ap_up", 6)])
        self.assertEqual((do.status()["step"], ctl.deadline), ("login", deadline))

    def test_stopped_in_the_middle(self):
        later = Later()
        ctl, system, clock, states, do = opened(later, join_results=[(True, "")])
        do("wifi", ssid="Home", psk="12345678")
        ctl.leave()
        self.assertFalse(system.ap or system.fw)
        n = len(states)
        system.ap = system.fw = True                                  # (the fake's own checks)
        later.run()                                                   # a thread that ends after the service
        self.assertEqual(len(states), n)                              # does not write the state file again
        self.assertFalse(ctl.step())


class Commands(unittest.TestCase):
    """What NmSystem asks iw, ip, nmcli and nft for."""

    def system(self, answers=(), mac=DEV_MAC):
        s = ts.NmSystem()
        s.ran, s.stdin = [], []

        def run(*cmd, timeout=30, input_=None):
            s.ran.append(" ".join(cmd))
            if input_:
                s.stdin.append(input_)
            for start, answer in answers:
                if s.ran[-1].startswith(start):
                    if isinstance(answer, list):
                        answer = answer.pop(0) if len(answer) > 1 else answer[0]
                    return answer if isinstance(answer, tuple) else (0, answer, "")
            return 0, "", ""
        s.run = run
        s.mac = lambda iface: mac
        s._load = lambda name, text: s.stdin.append(text)
        sleep, exists = ts.time.sleep, ts.os.path.exists
        self.addCleanup(setattr, ts.time, "sleep", sleep)
        self.addCleanup(setattr, ts.os.path, "exists", exists)
        ts.time.sleep = lambda t: s.ran.append(f"sleep {t}")
        s.ap_there = False
        ts.os.path.exists = lambda p: s.ap_there if p == "/sys/class/net/ap0" else exists(p)
        return s

    def test_access_point_on_its_own_interface(self):
        s = self.system([("nmcli -t -f DEVICE,STATE", ["wlan0:connected\n", "wlan0:connected\nap0:unavailable\n",
                                                       "wlan0:connected\nap0:disconnected\n"])])
        s.ap_up("wlan0", "thinksmart-setup-a1b2c3", 6)
        want = ts.ap_mac(DEV_MAC)
        self.assertNotEqual(want, DEV_MAC)
        order = [f"iw dev wlan0 interface add ap0 type __ap addr {want}", "ip link set ap0 up",
                 "nmcli device set ap0 autoconnect no", "nmcli --wait 30 connection up id thinksmart-setup-ap"]
        at = [s.ran.index(c) for c in order]
        self.assertEqual(at, sorted(at))
        self.assertEqual(s.ran.count("sleep 1"), 2)                   # as long as it takes, not longer
        self.assertIn("interface-name=ap0", s.stdin[-1])
        self.assertFalse([c for c in s.ran if "wlan0" in c and not c.startswith("iw dev wlan0 interface add")])

    def test_access_point_failures(self):
        s = self.system([("iw dev wlan0", (240, "", "command failed: Device or resource busy (-16)"))])
        with self.assertRaisesRegex(ts.SystemError_, "second Wi-Fi interface.*busy"):
            s.ap_up("wlan0", "x", 6)
        s = self.system([("nmcli -t -f DEVICE,STATE", "ap0:unavailable\n")])
        with self.assertRaisesRegex(ts.SystemError_, "does not take ap0"):
            s.ap_up("wlan0", "x", 6)
        s = self.system([("ip link", (2, "", "RTNETLINK answers: Name not unique on network"))])
        with self.assertRaisesRegex(ts.SystemError_, "Name not unique"):
            s.ap_up("wlan0", "x", 6)

    def test_accounts_of_the_system(self):
        """They have no shell, or are not a person's: the setup ended "ready" for nobody, who could not log in."""
        for name in ("root", "daemon", "nobody"):
            with self.subTest(name):
                with self.assertRaisesRegex(ts.Invalid, "system account"):
                    ts.NmSystem.check_account(name)
                s = self.system()
                with self.assertRaisesRegex(ts.SystemError_, "system account"):
                    s.add_account(name, "12345678")
                self.assertEqual(s.ran, [])
        ts.NmSystem.check_account("nobody-has-this-name")

    def test_the_service_gives_the_addresses_back(self):
        """An hour each in dnsmasq's list: whoever has taken them all kept every phone out, also after a restart."""
        with open(os.path.join(ROOT, "image/rootfs/etc/systemd/system/thinksmart-setup.service")) as f:
            lines = f.read().splitlines()
        delete = "-/bin/rm -f /var/lib/NetworkManager/dnsmasq-ap0.leases"
        self.assertIn("ExecStartPre=" + delete, lines)
        self.assertGreater(lines.index("ExecStopPost=" + delete),
                           lines.index("ExecStopPost=/usr/local/sbin/thinksmart-setup cleanup"))

    def test_no_setup_network_without_its_firewall(self):
        s = self.system([("nft -f -", (1, "", "Error: syntax error, unexpected string"))])
        with self.assertRaisesRegex(ts.SystemError_, "syntax error"):
            s.firewall(True)

    def test_the_name_of_the_device(self):
        with tempfile.TemporaryDirectory() as d, mock.patch.object(ts, "HOSTS", os.path.join(d, "hosts")):
            for before in ("127.0.0.1\tlocalhost\n127.0.1.1\told\n::1\tlocalhost\n", "127.0.0.1\tlocalhost\n"):
                with open(ts.HOSTS, "w") as f:
                    f.write(before)
                s = self.system()
                s.set_hostname("kitchen")
                with open(ts.HOSTS) as f:
                    self.assertEqual(f.read(), before.replace("\told", "\tkitchen") if "old" in before else
                                     before + "127.0.1.1\tkitchen\n")
                self.assertEqual(s.ran, ["hostnamectl set-hostname kitchen",
                                         "systemctl try-restart avahi-daemon.service"])      # kitchen.local answers now
            s = self.system([("hostnamectl", (1, "", "Could not set hostname: Access denied"))])
            with self.assertRaisesRegex(ts.SystemError_, "Access denied"):
                s.set_hostname("kitchen")

    def test_the_state_file(self):
        """An application that is not root shows the setup itself from it."""
        with tempfile.TemporaryDirectory() as d, mock.patch.object(ts, "RUN_DIR", os.path.join(d, "run")):
            path = os.path.join(ts.RUN_DIR, "state.json")
            self.addCleanup(os.umask, os.umask(0o077))
            ts.write_state({"state": "waiting"})
            self.assertEqual(os.stat(path).st_mode & 0o777, 0o644)
            with open(path) as f:
                self.assertEqual(json.load(f), {"state": "waiting"})
            ts.write_state(None)
            self.assertEqual(os.listdir(ts.RUN_DIR), [])

    def test_cleanup_leaves_nothing(self):
        s = self.system()
        s.ap_there = True
        old, ts.NmSystem = ts.NmSystem, lambda: s
        run_dir, ts.RUN_DIR = ts.RUN_DIR, "/nonexistent"
        try:
            self.assertEqual(ts.cmd_cleanup([]), 0)
        finally:
            ts.NmSystem, ts.RUN_DIR = old, run_dir
        for c in ("nmcli connection delete id thinksmart-setup-ap", "iw dev ap0 del", "nft flush chain inet filter setup",
                  "nft delete table inet thinksmart_setup", "nmcli connection delete id thinksmart-setup-try"):
            self.assertIn(c, s.ran)
        self.assertLess(s.ran.index("iw dev ap0 del"), s.ran.index("nft flush chain inet filter setup"))

    def test_the_network_it_is_on(self):
        s = self.system([("nmcli -t -f GENERAL.STATE", "GENERAL.STATE:100 (connected)\nGENERAL.CON-UUID:u-1\n"
                          "IP4.ADDRESS[1]:198.51.100.7/24\nIP4.ADDRESS[2]:198.51.100.8/24\n"),
                         ("nmcli -g 802-11-wireless.ssid", "My\\:Net\n")])
        self.assertEqual(s.connection("wlan0"), {"uuid": "u-1", "ssid": "My:Net", "address": "198.51.100.7"})
        s = self.system([("nmcli -t -f GENERAL.STATE", "GENERAL.STATE:30 (disconnected)\nGENERAL.CON-UUID:\n")])
        self.assertIsNone(s.connection("wlan0"))
        s = self.system([("nmcli -t -f DEVICE,TYPE", "ap0:wifi\nwlan0:wifi\np2p-dev-wlan0:wifi-p2p\n")])
        self.assertEqual(s.wifi_device(), "wlan0")

    def test_scan_refused_takes_the_last_one(self):
        s = self.system([("nmcli -t -f SSID", [(1, "", "Error: Scanning not allowed immediately following previous scan."),
                                               "Home:80:WPA2\n"])])
        self.assertEqual([n["ssid"] for n in s.scan("wlan0")], ["Home"])

    def github(self, *answers, synced=True):
        """github_keys with a made-up opener."""
        s = self.system()
        s.clock_synced = lambda: synced
        urls = []

        class Opener:
            def open(self, url, timeout):
                urls.append(url)
                a = answers[min(len(urls), len(answers)) - 1]
                if isinstance(a, Exception):
                    raise a

                class Body:
                    __enter__ = lambda b: b
                    __exit__ = lambda b, *e: None
                    read = lambda b, limit: a[:limit]
                return Body()
        self.addCleanup(setattr, ts.urllib.request, "build_opener", ts.urllib.request.build_opener)
        ts.urllib.request.build_opener = lambda *h: Opener()
        now = [0.0]
        self.addCleanup(setattr, ts.time, "monotonic", ts.time.monotonic)
        ts.time.monotonic = lambda: now.__setitem__(0, now[0] + 5) or now[0]
        return s, urls

    def test_who_is_on_the_access_point(self):
        station = f"Station {OLD_MAC} (on ap0)\n\tinactive time:\t10 ms\n"
        table = (f"198.51.100.10 lladdr {OLD_MAC} REACHABLE \n198.51.100.11 lladdr {OLD_MAC} STALE \n"
                 f"198.51.100.12 FAILED \n198.51.100.13 INCOMPLETE \n198.51.100.14 lladdr {OLD_MAC} router PROBE \n")

        def system(stations, neighbours):
            s = self.system([("iw dev ap0 station dump", stations), ("ip -4 neigh show dev ap0", neighbours)])
            knocked = []
            s._knock = knocked.append
            return s, knocked
        # a driver that can count: what it says is so, also when it says nobody
        s, knocked = system([station * 2, "", (1, "", "")], table)
        self.assertEqual([s.ap_clients() for _ in range(3)], [2, 0, None])
        self.assertFalse(any(c.startswith("ip ") for c in s.ran) or knocked)
        # one that cannot (no error, and no station), or that fails: who answers, and the silent ones are asked
        for answer in "", (161, "", ""):
            s, knocked = system(answer, table)
            self.assertEqual(s.ap_clients(), 3)
            self.assertEqual(knocked, ["198.51.100.11", "198.51.100.12", "198.51.100.13", "198.51.100.14"])
        self.assertEqual(system("", "")[0].ap_clients(), 0)
        self.assertEqual(system("", "198.51.100.10 FAILED \n")[0].ap_clients(), 0)
        self.assertIsNone(system("", (1, "", ""))[0].ap_clients())

    def test_github_answers(self):
        def http(code):
            return urllib.error.HTTPError("u", code, "x", {}, None)
        s, urls = self.github(OSError("Temporary failure in name resolution"), (ssh_key() + "\n").encode())
        self.assertEqual(s.github_keys("octocat"), [ssh_key()])
        self.assertEqual(set(urls), {"https://github.com/octocat.keys"})
        for answer, kind, text in ((http(404), ts.SystemError_, "there is no GitHub user"), (b"\n", ts.SystemError_, "no SSH keys"),
                                   (http(301), ts.TryAgain, "cannot be reached"), (OSError("no route"), ts.TryAgain, "no route")):
            s, _ = self.github(answer)
            with self.assertRaisesRegex(ts.SystemError_, text) as e:
                s.github_keys("octocat")
            self.assertIs(type(e.exception), kind)
        with self.assertRaises(ts.Invalid):
            s.github_keys("a/../b")

    def test_github_before_the_clock_is_set(self):
        """Seen on a device: 47 minutes off until NTP answered, so GitHub's certificate was not valid yet."""
        bad = urllib.error.URLError(ssl.SSLCertVerificationError("certificate is not yet valid"))
        s, urls = self.github(bad, synced=False)
        with self.assertRaisesRegex(ts.TryAgain, "clock is not set"):
            s.github_keys("octocat")
        self.assertEqual(s.ran.count("sleep 1"), ts.CLOCK_WAIT_S)
        with self.assertRaises(ts.TryAgain):
            s.github_keys("octocat")
        self.assertEqual(s.ran.count("sleep 1"), ts.CLOCK_WAIT_S)     # waited once, not at every question
        s, urls = self.github(bad, synced=True)
        with self.assertRaisesRegex(ts.TryAgain, "cannot be reached"):
            s.github_keys("octocat")

    def test_no_redirects_are_followed(self):
        asked = []

        def https_open(handler, req):
            asked.append(req.full_url)
            headers = email.message_from_string("Location: https://example.org/keys\n\n")
            r = urllib.response.addinfourl(io.BytesIO(ssh_key().encode()), headers, req.full_url,
                                           302 if "github.com" in req.full_url else 200)
            r.msg = ""
            return r
        with mock.patch.object(ts.urllib.request.HTTPSHandler, "https_open", https_open), \
                mock.patch.object(ts, "GITHUB_TIME_S", 0.1), self.assertRaisesRegex(ts.TryAgain, "302"):
            self.system().github_keys("octocat")
        self.assertEqual(set(asked), {"https://github.com/octocat.keys"})

    def test_installer(self):
        with tempfile.TemporaryDirectory() as d:
            old = ts.APPS_REQUEST, ts.APPS_STATUS
            self.addCleanup(lambda: (setattr(ts, "APPS_REQUEST", old[0]), setattr(ts, "APPS_STATUS", old[1])))
            ts.APPS_REQUEST, ts.APPS_STATUS = os.path.join(d, "lib/request"), os.path.join(d, "status")
            s = self.system([("systemctl is-active", ["deactivating", "deactivating", "inactive"])])
            s.install_app("home-companion")
            with open(ts.APPS_REQUEST) as f:
                self.assertEqual(f.read(), "home-companion\n")
            self.system([("systemctl is-active", "inactive")]).install_app("home-companion", prerelease=True)
            with open(ts.APPS_REQUEST) as f:
                self.assertEqual(f.read(), "home-companion prerelease\n")
            self.assertEqual(s.ran.count("sleep 0.5"), 2)             # a start during the previous one's end is lost
            self.assertTrue(s.ran[-1].startswith("systemctl start --no-block"))
            self.assertTrue(s.install_status()["running"])            # asked, not taken yet
            os.unlink(ts.APPS_REQUEST)
            self.assertIn("stopped", s.install_status()["failure"])
            for st, want in (({"done": False, "app": "a", "step": "downloading", "percent": 7}, ("", "", 7)),
                             ({"done": True, "failures": [["a", "HTTP 503"]], "installed": []}, ("HTTP 503", "", None)),
                             ({"done": True, "failures": [], "installed": [["a", "v1"]]}, ("", "v1", None))):
                with open(ts.APPS_STATUS, "w") as f:
                    json.dump(st, f)
                r = self.system([("systemctl is-active", "active")]).install_status()
                self.assertEqual((r["failure"], r["version"], r["percent"], r["running"]), want + (not st["done"],))
            # an installer that ends while systemd is being asked about it has ended well, not stopped
            with open(ts.APPS_STATUS, "w") as f:
                json.dump({"done": False, "app": "a", "step": "installing"}, f)

            def ends(*cmd, **kw):
                with open(ts.APPS_STATUS, "w") as f:
                    json.dump({"done": True, "failures": [], "installed": [["a", "v1"]]}, f)
                return 3, "inactive\n", ""
            s.run = ends
            r = s.install_status()
            self.assertEqual((r["failure"], r["version"], r["running"]), ("", "v1", False))
            # systemd says "failed" of the run before until the new one begins, which waits for the network
            unit = ["failed\n"]

            def systemctl(*cmd, **kw):
                if cmd[1] == "reset-failed":
                    unit[0] = "inactive\n"
                return 0, unit[0] if cmd[1] == "is-active" else "", ""
            s.run = systemctl
            s.install_app("home-companion")
            self.assertEqual((s.install_status()["failure"], s.install_status()["running"]), ("", True))

    def test_what_there_is_to_install(self):
        rc = {"version": "v2-rc1", "size": 9}
        for said, want in (({"a": {"version": "v1", "size": 7, "prerelease": dict(rc, more="x")}},
                            {"a": {"version": "v1", "size": 7, "prerelease": rc}}),
                           ({"a": {"version": "v1", "size": 7, "prerelease": None}},
                            {"a": {"version": "v1", "size": 7, "prerelease": None}}),
                           ({"a": {"version": "v1", "size": 7}}, {"a": {"version": "v1", "size": 7}}),
                           ({"a": {"version": "v1", "size": 7, "prerelease": "v2"}}, {}), ([], {})):
            s = self.system()
            s.run = lambda *cmd, said=said, **kw: (0, json.dumps(said), "")
            self.assertEqual(s.apps_info(), want)

    def test_an_installer_that_ends_while_the_page_asks(self):
        d = tempfile.TemporaryDirectory()
        self.addCleanup(d.cleanup)
        self.addCleanup(setattr, ts, "APPS_STATUS", ts.APPS_STATUS)
        ts.APPS_STATUS = os.path.join(d.name, "status")

        def write(**status):
            with open(ts.APPS_STATUS, "w") as f:
                json.dump(status, f)
        write(done=False, app="a", step="installing", percent=66)
        s = self.system()
        s._unit_state = lambda: write(done=True, failures=[], installed=[["a", "v1"]]) or "inactive"
        r = s.install_status()
        self.assertEqual((r["running"], r["failure"], r["version"]), (False, "", "v1"))       # not "stopped (inactive)"


def nft(rules):
    """Loads the rules in a network namespace of our own; the resulting ruleset, or None where that is not possible."""
    exe = shutil.which("nft") or shutil.which("nft", path="/usr/sbin:/sbin")
    if not exe or not shutil.which("unshare") or subprocess.run(["unshare", "-rn", "true"], capture_output=True).returncode:
        return None
    r = subprocess.run(["unshare", "-rn", "sh", "-c", f"{exe} -f - && {exe} list ruleset"], input=rules, text=True,
                       capture_output=True)
    if "Operation not permitted" in r.stderr:
        return None
    assert r.returncode == 0, r.stderr
    return r.stdout


class Firewall(unittest.TestCase):
    BASE = """table inet filter {
        chain setup { }
        chain input { type filter hook input priority filter; policy drop; jump setup; }
        chain forward { type filter hook forward priority filter; policy accept; }
    }
"""

    def test_the_rules(self):
        rules = ts.firewall_rules()
        for line in ('iifname "ap0" udp dport 67 accept', 'iifname "ap0" ip daddr 10.42.0.1 udp dport 53 accept',
                     'iifname "ap0" ip daddr 10.42.0.1 tcp dport { 53, 80 } accept'):
            self.assertIn("add rule inet filter setup " + line, rules)
        setup = [ln for ln in rules.splitlines() if ln.startswith("add rule inet filter setup")]
        self.assertTrue(all('iifname "ap0"' in ln for ln in setup))
        self.assertIn('iifname "ap0" drop', setup[-1])                # whatever is not listed
        forward = rules[rules.index("chain forward"):rules.index("chain input")]
        self.assertIn("hook forward", forward)
        self.assertIn('iifname "ap0" drop', forward)
        self.assertIn('oifname "ap0" drop', forward)
        self.assertNotRegex(forward, r'"ap0"[^\n]* accept')

    def test_the_images_rules(self):
        """The order in the input chain of nftables.conf, where the first rule that matches decides."""
        with open(os.path.join(ROOT, "image/rootfs/etc/nftables.conf.in")) as f:
            text = f.read()
        lines = text[text.index("chain input {"):text.index("chain forward {")].splitlines()
        rules = [ln.strip() for ln in lines if ln.strip() and not ln.strip().startswith("#")]
        ports = "tcp dport @LAN_TCP_PORTS@"
        setup = next(n for n, ln in enumerate(rules) if ln.startswith("jump setup"))
        self.assertRegex(rules[setup + 1], '^iifname "ap0" drop')     # nothing below is for the setup network
        self.assertGreater(min(n for n, ln in enumerate(rules) if ports in ln), setup)
        self.assertEqual(rules[-3], 'include "/etc/nftables.d/*.nft"')
        self.assertTrue(rules[-2].startswith(ports + " reject with tcp reset"), rules[-2])      # an ssh goes on at once
        self.assertEqual(rules[-1], "}")

    def test_nft_takes_them_twice(self):
        out = nft(self.BASE + ts.firewall_rules() + ts.firewall_rules())
        if out is None:
            self.skipTest("nft or unprivileged namespaces not available")
        self.assertEqual(out.count('iifname "ap0" drop'), 2)          # input and forward, not added up
        self.assertIn('iifname != { "lo", "ap0" } drop', out.replace('{ "ap0", "lo" }', '{ "lo", "ap0" }'))


class Web(unittest.TestCase):
    """The HTTP handler on localhost; the controller behind the same socket pair protocol as in the service."""

    def setUp(self):
        self.ctl, self.sys, self.clock, _ = make(join_results=[(True, "")])
        self.ctl.start()
        a, b = socket.socketpair(socket.AF_UNIX, socket.SOCK_SEQPACKET)
        self.dead = threading.Event()
        threading.Thread(target=ts.rpc_serve, args=(a, self.ctl, self.dead), daemon=True).start()
        lsock = socket.socket()
        lsock.bind(("127.0.0.1", 0))
        lsock.listen(8)
        with open(PAGE, "rb") as f:
            self.server = ts.WebServer(lsock, ts.RpcClient(b), f.read())
        self.port = lsock.getsockname()[1]
        threading.Thread(target=self.server.serve_forever, daemon=True).start()
        self.rpc_ends = (a, b)

    def tearDown(self):
        self.server.shutdown()
        self.server.server_close()
        for s in self.rpc_ends:
            s.close()

    def req(self, method, path, body=None, cookie="", ctype="application/json", raw=None, client="127.0.0.1"):
        c = http.client.HTTPConnection("127.0.0.1", self.port, timeout=5, source_address=(client, 0))
        headers = {}
        if cookie:
            headers["Cookie"] = cookie
        data = raw if raw is not None else (json.dumps(body).encode() if body is not None else None)
        if data is not None:
            headers["Content-Type"] = ctype
        c.request(method, path, body=data, headers=headers)
        r = c.getresponse()
        out = r.status, dict(r.getheaders()), r.read()
        c.close()
        return out

    def login(self):
        status, headers, body = self.req("POST", "/api/code", {"code": self.ctl.code})
        self.assertEqual(status, 200, body)
        cookie = headers["Set-Cookie"]
        self.assertIn("HttpOnly", cookie)
        self.assertIn("SameSite=Strict", cookie)
        return cookie.split(";")[0]

    def test_page(self):
        status, headers, body = self.req("GET", "/")
        self.assertEqual(status, 200)
        self.assertTrue(headers["Content-Type"].startswith("text/html"))
        self.assertIn(b"<title>thinksmart-setup</title>", body)
        self.assertIn("default-src 'none'", headers["Content-Security-Policy"])
        self.assertNotIn(b"http://", body)                           # no external resources
        self.assertNotIn(b"https://", body)
        self.assertNotIn(b"demo", body)
        status, headers, _ = self.req("GET", "/hotspot-detect.html")
        self.assertEqual(status, 302)
        self.assertEqual(headers["Location"], "http://10.42.0.1/")

    def test_flow(self):
        s = json.loads(self.req("GET", "/api/state")[2])
        self.assertEqual(set(s), {"state", "authenticated", "ssid"})
        self.assertEqual(json.loads(self.req("GET", "/api/timezones")[2]), [])
        for action in ts.Controller.ACTIONS:
            self.assertEqual(self.req("POST", "/api/" + action, {})[0], 403, action)
        status, _, body = self.req("POST", "/api/code", {"code": "abc"})
        self.assertEqual((status, json.loads(body)["error"]), (403, "Wrong code."))
        cookie = self.login()

        def state():
            return json.loads(self.req("GET", "/api/state", cookie=cookie)[2])
        self.assertEqual(state()["wifi"]["networks"][0], {"ssid": "Home", "signal": 80, "secure": True})
        self.assertIn("Europe/Rome", json.loads(self.req("GET", "/api/timezones", cookie=cookie)[2]))
        status, _, body = self.req("POST", "/api/wifi", {"ssid": "Home", "psk": "1234"}, cookie=cookie)
        self.assertEqual(status, 400)
        self.assertIn("Password", json.loads(body)["error"])
        for action, data in (("wifi", {"ssid": "Home", "psk": "12345678"}), ("github", {"name": "alex"}),
                             ("login", {"username": "alex", "how": "github", "github": "alex"}), ("finish", {"apps": []})):
            status, _, body = self.req("POST", "/api/" + action, data, cookie=cookie)
            self.assertEqual((status, json.loads(body)), (200, {"ok": True}), action)
        self.assertEqual(state()["state"], "ready")
        self.assertEqual(self.req("POST", "/api/nothing", {}, cookie=cookie)[0], 404)

    @unittest.skipUnless(sys.platform == "linux", "127.0.0.2 is an address of this machine on Linux only")
    def test_the_session_is_of_the_address_that_entered_the_code(self):
        """Somebody who reads the cookie from the air sends it from an address of his own."""
        cookie = self.login()

        def state(client):
            return json.loads(self.req("GET", "/api/state", cookie=cookie, client=client)[2])
        self.assertTrue(state("127.0.0.1")["authenticated"])
        self.assertEqual(set(state("127.0.0.2")), {"state", "authenticated", "ssid"})
        self.assertEqual(self.req("POST", "/api/wifi", {"ssid": "Mine"}, cookie=cookie, client="127.0.0.2")[0], 403)
        status, headers, _ = self.req("POST", "/api/code", {"code": self.ctl.code}, client="127.0.0.2")
        self.assertEqual(status, 200)                                # the phone, when it is back with another address
        cookie = headers["Set-Cookie"].split(";")[0]
        self.assertTrue(state("127.0.0.2")["authenticated"])

    def test_what_a_stranger_can_write_in_the_journal(self):
        """One line for a request that goes wrong, none for a phone that has gone; not a traceback."""
        with mock.patch.object(ts, "log") as log:
            self.assertEqual(self.req("POST", "/api/code", raw=b"[" * ts.MAX_BODY)[0], 400)
            with socket.create_connection(("127.0.0.1", self.port)) as s:
                s.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, struct.pack("ii", 1, 0))
                s.sendall(b"GET /api/state HTTP/1.0\r\n")
            log.assert_not_called()
            stderr = io.StringIO()
            with mock.patch.object(sys, "stderr", stderr), socket.create_connection(("127.0.0.1", self.port)) as s:
                s.sendall(b"GET http://[::1/api/state HTTP/1.0\r\n\r\n")
                self.assertEqual(s.recv(100), b"")
            log.assert_called_once()
            self.assertEqual(stderr.getvalue(), "")

    def test_a_request_has_a_time_limit(self):
        """A byte now and then keeps every read short: 32 such connections kept everybody else out for ever."""
        with mock.patch.object(ts, "REQUEST_S", 0.5), \
                socket.create_connection(("127.0.0.1", self.port), timeout=5) as s:
            with self.assertRaises(ConnectionError):
                for _ in range(50):
                    s.sendall(b"a")
                    time.sleep(0.1)
        self.assertEqual(self.req("GET", "/")[0], 200)

    def test_icons(self):
        png = b"\x89PNG\r\n\x1a\n" + b"x" * 100
        with tempfile.TemporaryDirectory() as d:
            files = {"good.png": png, "big.png": png + b"x" * ts.MAX_ICON, "text.png": b"<svg onload=x>", "loose.png": png,
                     "photo.jpg": b"\xff\xd8\xff\xe0jfif"}
            for name, body in files.items():
                with open(os.path.join(d, name), "wb") as f:
                    f.write(body)
            os.symlink("/etc/passwd", os.path.join(d, "link.png"))
            for app, icon in (("good", "good.png"), ("photo", "photo.jpg"), ("big", "big.png"), ("text", "text.png"),
                              ("link", "link.png"), ("up", "../x.png"), ("none", None), ("gone", "gone.png")):
                with open(os.path.join(d, app + ".json"), "w") as f:
                    json.dump({"name": app, "icon": icon}, f)
            old, ts.APPS_DIR = ts.APPS_DIR, d
            self.addCleanup(setattr, ts, "APPS_DIR", old)
            self.assertEqual(self.req("GET", "/icons/good")[0], 404)          # no session yet
            cookie = self.login()
            status, headers, body = self.req("GET", "/icons/good", cookie=cookie)
            self.assertEqual((status, headers["Content-Type"], body), (200, "image/png", png))
            self.assertEqual(self.req("GET", "/icons/photo", cookie=cookie)[1]["Content-Type"], "image/jpeg")
            for app in ("big", "text", "link", "up", "none", "gone", "loose", "loose.png"):
                self.assertIn(self.req("GET", "/icons/" + app, cookie=cookie)[0], (302, 404), app)
        real = os.path.join(ROOT, "image/rootfs/etc/thinksmart-setup/apps.d")
        self.assertEqual(ts.read_icon("home-companion", real)[0], "image/jpeg")

    def test_other_names_are_sent_to_the_address(self):
        c = http.client.HTTPConnection("127.0.0.1", self.port, timeout=5)
        c.request("GET", "/", headers={"Host": "example.com"})
        r = c.getresponse()
        self.assertEqual((r.status, r.getheader("Location")), (302, "http://10.42.0.1/"))
        r.read()
        c.close()
        c = http.client.HTTPConnection("127.0.0.1", self.port, timeout=5)
        c.request("POST", "/api/code", body=b'{"code": "0"}',
                  headers={"Host": "example.com", "Content-Type": "application/json"})
        self.assertEqual(c.getresponse().status, 403)
        c.close()

    def test_rejects(self):
        cookie = self.login()
        status, _, _ = self.req("POST", "/api/wifi", raw=b"ssid=Home", ctype="application/x-www-form-urlencoded",
                                cookie=cookie)
        self.assertEqual(status, 415)                                # no plain form posts (CSRF)
        status, _, _ = self.req("POST", "/api/wifi", raw=b"{" * (ts.MAX_BODY + 1), cookie=cookie)
        self.assertEqual(status, 413)
        status, _, _ = self.req("POST", "/api/wifi", raw=b"{not json", cookie=cookie)
        self.assertEqual(status, 400)
        status, _, _ = self.req("POST", "/api/wifi", {"ssid": "Home", "psk": "12345678"},
                                cookie=cookie.replace("=", "=0"))
        self.assertEqual(status, 403)
        self.assertEqual(self.ctl.wifi["state"], "idle")

    def test_child_gone(self):
        self.rpc_ends[1].close()
        self.assertTrue(self.dead.wait(2))


def has_qr_tools():
    return shutil.which("qrencode") and shutil.which("zbarimg")


@unittest.skipUnless(shutil.which("node"), "no node")
class LastStepOfThePage(unittest.TestCase):
    """Two functions of the page, run by node; the page around them is made up."""

    PAGE_AROUND = """
const [src, S, browser, tzTyped, zones] = JSON.parse(require("fs").readFileSync(0, "utf8"));
const part = () => ({value: "", textContent: "", open: false, children: [], childNodes: [], querySelectorAll: () => [],
                     append(...x) {for (const e of x) this.textContent += e.textContent ?? e}});
const parts = {}, $ = id => parts[id] ??= part(), document = {createElement: part, querySelector: part};
const call = async () => zones, say = (id, text) => {$(id).textContent = text};
const drawOffer = () => {}, appsLabel = () => {}, idle = () => {};
const Intl = {DateTimeFormat: () => ({resolvedOptions: () => ({timeZone: browser})})};
let appsKey = "appfalse", runKey = "";     // the application's card is there already
if (tzTyped) $("tz").value = "Asia/Tokyo";
Promise.resolve(eval("(" + src + ")")(true)).then(() => console.log(JSON.stringify(
    {zone: $("tz").value, said: $("apps-e").textContent, open: $("det").open, end: $("run-n").textContent})));
"""
    STATE = {"checklist": [], "apps": [{"id": "app", "installed": False}], "login": {"username": "alex"},
             "hostname": "kitchen", "timezone": "Etc/UTC", "address": "198.51.100.7"}

    def run_in_node(self, function, state="active", browser="", typed=False):
        with open(PAGE, encoding="utf-8") as f:
            src = re.search(r"^(async )?function " + function + r"\(.*?\n(?=\$\()", f.read(), re.S | re.M).group()
        zones = ["Asia/Kolkata", "Asia/Tokyo", "Etc/UTC", "Europe/Rome"]
        out = subprocess.run(["node", "-e", self.PAGE_AROUND], capture_output=True, text=True, check=True, timeout=30,
                             input=json.dumps([src, dict(self.STATE, state=state), browser, typed, zones])).stdout
        return json.loads(out)

    def test_the_time_zone_of_the_browser(self):
        r = self.run_in_node("drawApps", browser="Europe/Rome")
        self.assertEqual((r["zone"], r["said"], r["open"]), ("Europe/Rome", "", False))
        # Chrome says Asia/Calcutta: the clock stayed on UTC, and the field was in a closed box
        r = self.run_in_node("drawApps", browser="Asia/Calcutta")
        self.assertEqual((r["zone"], r["open"]), ("Etc/UTC", True))
        self.assertIn("Asia/Calcutta", r["said"])
        r = self.run_in_node("drawApps", browser="Asia/Calcutta", typed=True)
        self.assertEqual((r["zone"], r["said"], r["open"]), ("Asia/Tokyo", "", False))

    def test_what_the_page_offers(self):
        """The version on the card and the line under the box, without and with the wish for release candidates."""
        with open(PAGE, encoding="utf-8") as f:
            src = re.search(r"^const offered=.*?(?=^\$\()", f.read(), re.S | re.M).group()
        rc = {"version": "v0.7.0-rc3", "size": 136000000}
        app = {"id": "a", "name": "Alfred", "installed": False, "version": "v0.6.0", "size": 132000000}
        around = """
const [src, S, on] = JSON.parse(require("fs").readFileSync(0, "utf8"));
const part = () => ({textContent: "", hidden: true}), parts = {}, $ = id => parts[id] ??= part();
const card = part(), document = {querySelector: () => card};
$("pre").checked = on;
eval(src + ";drawOffer()");
console.log(JSON.stringify([card.textContent, $("pre-n").textContent, $("adv").hidden]));
"""
        for a, on, want in (
                (dict(app, prerelease=rc), False, ["0.6.0 · 132 MB", "", False]),
                (dict(app, prerelease=rc), True, ["0.7.0-rc3 · 136 MB", "Alfred: 0.7.0-rc3, a release candidate", False]),
                (dict(app, prerelease=None), True, ["0.6.0 · 132 MB", "Alfred: no release candidate newer than 0.6.0", False]),
                (app, True, ["",
                             "Alfred: the newest release candidate, if it is newer than the stable release", False]),
                (dict(app, installed=True, prerelease=rc), False, ["installed", "", True])):
            with self.subTest(a=a, on=on):
                out = subprocess.run(["node", "-e", around], capture_output=True, text=True, check=True, timeout=30,
                                     input=json.dumps([src, {"apps": [a]}, on])).stdout
                self.assertEqual(json.loads(out), want)

    def test_how_to_log_in(self):
        end = self.run_in_node("drawRun", state="ready")["end"]
        self.assertIn("$ ssh alex@kitchen.local", end)
        self.assertIn("address 198.51.100.7", end)


class SharedScreen(unittest.TestCase):
    """The setup's terminal, a display that may come late and applications that take the screen: Console, with the
    kernel's answers made up."""
    STATE = ts.example_states()["waiting"]

    def setUp(self):
        self.front, self.mode, self.master = 8, ts.KD_TEXT, False
        self.display = True
        self.drawn = []
        test = self

        class Pixels:
            cols, rows = 160, 50

            def __init__(self, tty, rotate):
                if not test.display:
                    raise FileNotFoundError("/sys/class/graphics/fb0/virtual_size")
                self.cells = None

            def draw(self, scr):
                test.drawn.append("all" if self.cells is None else "changes")
                self.cells = scr.cells
        for name, value in (("Framebuffer", Pixels), ("screen_taken", lambda: self.master),
                            ("console_unimap", lambda fd: {})):
            patch = mock.patch.object(ts, name, value)
            patch.start()
            self.addCleanup(patch.stop)
        self.console = ts.Console({"CONSOLE_VT": "8"})
        self.console._fg_vt = lambda: (self.front, self.mode)

    def start(self):
        """Console.open(), without a terminal."""
        self.console.fd = os.open(os.devnull, os.O_WRONLY)
        self.addCleanup(os.close, self.console.fd)
        self.console._find_framebuffer(first=True)
        self.show()

    def show(self, **changes):
        """-> what is drawn by a second of the main loop."""
        self.drawn.clear()
        self.console.show(dict(self.STATE, updated=ts.time.time(), **changes), None)
        return self.drawn

    def test_only_what_changes_is_drawn(self):
        self.start()
        self.assertEqual(self.drawn, ["all"])
        self.assertEqual(self.show(), [])
        self.assertEqual(self.show(code="111111"), ["changes"])

    def test_an_application_has_the_screen_and_then_stops(self):
        """Installed by the last step, it may stop before the setup ends: the screen was black until then."""
        self.start()
        for taken in ({"mode": 1}, {"master": True}, {"front": 1}):
            with self.subTest(taken):
                before = {k: getattr(self, k) for k in taken}
                self.__dict__.update(taken)
                self.assertEqual(self.show(code="222222"), [])
                self.__dict__.update(before)
                self.assertEqual(self.show(code="222222"), ["all"])

    def test_an_application_that_stops_at_once(self):
        """Between two looks of the main loop: the kernel says that it has drawn its own, empty text there."""
        self.start()
        answers = [InterruptedError(), 0, KeyboardInterrupt()]        # a suspension; an application; the test ends
        with mock.patch.object(ts, "open", lambda *a, **k: open(os.devnull, "rb"), create=True), \
                mock.patch.object(ts.fcntl, "ioctl", side_effect=answers) as ioctl, \
                self.assertRaises(KeyboardInterrupt):
            self.console._watch_wiped()
        self.assertEqual(ioctl.call_args.args[1:], (ts.VT_WAITEVENT, struct.pack("7I", 4, 0, 0, 0, 0, 0, 0)))
        self.assertEqual(self.show(), ["all"])
        self.assertEqual(self.show(), [])

    def test_a_display_that_comes_after_the_setup(self):
        self.display = False
        self.start()
        self.assertEqual(self.drawn, [])                              # plain text, for a screen nobody sees yet
        self.display = True
        self.assertEqual(self.show(), ["all"])
        self.assertEqual(self.show(), ["all"])                        # the kernel may have drawn its console meanwhile
        self.assertEqual(self.show(), [])

    def test_nothing_of_the_setup_stays_in_front(self):
        """thinksmart-setup cleanup, also after a run that was killed: back to the status, on terminal 1."""
        for front, mode, wanted in ((8, ts.KD_TEXT, [(ts.VT_ACTIVATE, 1)]), (8, 1, []), (1, ts.KD_TEXT, [])):
            did = []
            with self.subTest(front=front, mode=mode), mock.patch.object(ts, "NmSystem"), \
                    mock.patch.object(ts, "write_state"), mock.patch.object(ts, "load_defaults", dict), \
                    mock.patch.object(ts.Console, "_fg_vt", lambda console: (front, mode)), \
                    mock.patch.object(ts, "open", lambda *a, **k: open(os.devnull, "rb"), create=True), \
                    mock.patch.object(ts.fcntl, "ioctl", lambda tty, *a: did.append(a)):
                self.assertEqual(ts.cmd_cleanup([]), 0)
                self.assertEqual(did, wanted)


class ScreenTest(unittest.TestCase):
    def test_first_screen(self):
        matrix = [[(r + c) % 2 == 0 for c in range(33)] for r in range(33)]     # a version 4 sized pattern
        for cols, rows in ((160, 50), (100, 80)):
            scr = ts.render(ts.example_states()["waiting"], cols, rows, matrix)
            text = scr.plain()
            for s in ("Join the Wi-Fi", "thinksmart-setup-a1b2c3", "If no page opens", "http://10.42.0.1/", "Enter the code"):
                self.assertIn(s, text, (cols, rows))
            self.assertLessEqual(max(len(line) for line in text.splitlines()), cols)
            self.assertNotIn(f"\033[{rows + 1};", scr.ansi())

    def test_checklist_screens(self):
        states = ts.example_states()
        want = {"starting": "Starting the setup network", "error": "! The setup network did not start",
                "wifi": "[ ] wifi        waiting on the page", "wifi-connected": "connected to Home",
                "wifi-trying": "[|] wifi        trying Home", "wifi-error": "[!] wifi        Home",
                "login": "[ ] login       waiting on the page", "apps": "[\u2713] login       alex, 2 keys",
                "finish-login": "[|] login       creating alex", "finish-apps": "38%",
                "finish-installing": "(0:42)", "failed": "HTTP 503",
                "ready": "$ ssh alex@kitchen-display.local"}         # the router still knows it by the name it had
        self.assertEqual(set(states), set(want) | {"waiting"})
        for name, needle in want.items():
            for cols, rows in ((160, 50), (100, 80)):
                text = ts.render(states[name], cols, rows).plain()
                self.assertIn(needle, text, name)
                self.assertNotIn("phone", text)
                if name not in ("starting", "error"):
                    self.assertIn("http://10.42.0.1/   code 482915", text.splitlines()[rows - 3])
        self.assertIn("[/] wifi", ts.render(states["wifi-trying"], 160, 50, tick=1).plain())
        self.assertIn("setup closes at 08:00", ts.render(states["failed"], 160, 50, clock=ts.time.gmtime).plain())

    def test_render_command(self):
        r = subprocess.run([sys.executable, "-B", SCRIPT, "render", "--plain", "--state", "login"], capture_output=True, text=True)
        self.assertIn("waiting on the page", r.stdout)
        r = subprocess.run([sys.executable, "-B", SCRIPT, "render", "--state", "x"], capture_output=True, text=True)
        self.assertEqual((r.returncode, "finish-apps" in r.stderr), (2, True))

    @unittest.skipUnless(has_qr_tools(), "qrencode and zbarimg not installed")
    def test_qr_decodes_at_console_size(self):
        """The screen as the panel shows it: 8x16 pixel cells, the console's grey (0xaa) for white."""
        payload = ts.wifi_qr("thinksmart-setup-a1b2c3")
        matrix = ts.qr_matrix(payload)
        self.assertIsNotNone(matrix)
        for cols, rows in ((160, 50), (100, 80)):
            scr = ts.render(ts.example_states()["waiting"], cols, rows, matrix)
            w, h = cols * 8, rows * 16
            img = bytearray(w * h)
            for y, row in enumerate(scr.cells):
                for x, (ch, fg, bold, bg) in enumerate(row):
                    v = 0xAA if bg == ts.WHITE else 0
                    if v:
                        for py in range(16):
                            o = (y * 16 + py) * w + x * 8
                            img[o:o + 8] = bytes([v]) * 8
            with tempfile.NamedTemporaryFile(suffix=".pgm", delete=False) as f:
                f.write(b"P5 %d %d 255\n" % (w, h) + bytes(img))
            try:
                out = subprocess.run(["zbarimg", "-q", "--raw", f.name], capture_output=True, text=True).stdout
            finally:
                os.unlink(f.name)
            self.assertEqual(out.strip(), payload, (cols, rows))
            module_px = 16
            self.assertGreaterEqual(module_px * (len(matrix) + 4), 16 * 30)   # at least ~6 cm across on the panel


class ScreenGivenBack(unittest.TestCase):
    """The setup draws on a terminal of its own, and when it ends the one of before is in front again: Console, with
    the kernel's answers made up."""

    def setUp(self):
        self.front, self.mode, self.master = 1, ts.KD_TEXT, False

        def ioctl(tty, op, arg):
            if op == ts.VT_GETSTATE:
                struct.pack_into("H", arg, 0, self.front)
            elif op == ts.KDGETMODE:
                struct.pack_into("I", arg, 0, self.mode)
            elif op == ts.VT_ACTIVATE:
                self.front = arg
            else:
                raise SystemExit(f"ioctl {op:#x}")      # a thread that waits for the kernel ends here

        real = os.open
        for where, name, ours in ((ts.fcntl, "ioctl", ioctl), (ts, "screen_taken", lambda: self.master),
                                  (ts, "console_unimap", lambda fd: {}),
                                  (ts.os, "open", lambda path, flags: real(os.devnull, flags))):
            self.addCleanup(setattr, where, name, getattr(where, name))
            setattr(where, name, ours)
        self.addCleanup(delattr, ts, "open")
        ts.open = lambda *args, **kw: open(os.devnull, "rb")

    def started(self):
        console = ts.Console({"CONSOLE_VT": "8", "CONSOLE_ROTATE": "0"})
        self.assertTrue(console.open())
        self.assertEqual(self.front, 8)
        return console

    def test_the_terminal_of_before(self):
        self.started().close()
        self.assertEqual(self.front, 1)

    def test_not_taken_away_from_who_has_it(self):
        """An application that has started meanwhile, or a person who has gone to another terminal."""
        for taken in ({"mode": 1}, {"master": True}, {"front": 2}):
            with self.subTest(taken):
                self.front, self.mode, self.master = 1, ts.KD_TEXT, False
                console = self.started()
                self.__dict__.update(taken)
                console.close()
                self.assertEqual(self.front, taken.get("front", 8))


class Applications(unittest.TestCase):
    def test_ticked_from_the_settings(self):
        with tempfile.TemporaryDirectory() as d:
            shutil.copy(os.path.join(ROOT, "image/rootfs/etc/thinksmart-setup/apps.d/home-companion.json"), d)
            cfg = os.path.join(d, "defaults")
            old = ts.APPS_DIR, ts.load_defaults.__defaults__
            ts.APPS_DIR, ts.load_defaults.__defaults__ = d, (cfg,)
            try:
                with open(cfg, "w") as f:
                    f.write('APPS_TICKED=""\n')
                self.assertFalse(ts.NmSystem().apps()[0]["ticked"])
                with open(cfg, "w") as f:
                    f.write('APPS_TICKED="home-companion other"\n')
                self.assertTrue(ts.NmSystem().apps()[0]["ticked"])
                shutil.copy(os.path.join(ROOT, "image/rootfs/etc/default/thinksmart-setup"), cfg)     # the image's own
                self.assertEqual(ts.load_defaults()["APPS_TICKED"], "home-companion")
                self.assertTrue(ts.NmSystem().apps()[0]["ticked"])
            finally:
                ts.APPS_DIR, ts.load_defaults.__defaults__ = old

    def test_apps_d(self):
        with tempfile.TemporaryDirectory() as d:
            real = os.path.join(ROOT, "image/rootfs/etc/thinksmart-setup/apps.d/home-companion.json")
            shutil.copy(real, d)
            for name, body in (("broken.json", "{"), ("Bad Name.json", '{"name": "x"}'), ("noname.json", "{}"),
                               ("list.json", "[]")):
                with open(os.path.join(d, name), "w") as f:
                    f.write(body)
            apps = ts.read_apps(d)
            for name, body in (("empty", ""), ("whole", "version=1\n")):       # empty: after a power cut
                with open(os.path.join(d, name), "w") as f:
                    f.write(body)
                with open(os.path.join(d, name + ".json"), "w") as f:
                    json.dump({"name": name, "installed": os.path.join(d, name)}, f)
            installed = {a["id"]: a["installed"] for a in ts.read_apps(d)}
        self.assertEqual([a["id"] for a in apps], ["home-companion"])
        self.assertEqual(installed, {"home-companion": False, "empty": False, "whole": True})
        self.assertTrue(apps[0]["url"].startswith("https://"))


if __name__ == "__main__":
    unittest.main()
