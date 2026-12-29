# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 Andrea Mattera
"""What thinksmart-setup does to the system, done by its real code (NmSystem): the networks with a made-up
NetworkManager, the logins, the firewall, the names and the web server for real. The real part makes users and changes
the sshd, sudo and firewall of the machine it runs on, so it runs only as root with THINKSMART_TEST_SYSTEM=1, in a
container that is thrown away (.github/workflows/ci.yml has the command)."""
import configparser
import http.client
import importlib.machinery
import importlib.util
import itertools
import os
import random
import shutil
import signal
import socket
import struct
import subprocess
import sys
import tempfile
import time
import unittest
from unittest import mock

ROOTFS = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "rootfs")

sys.dont_write_bytecode = True
_loader = importlib.machinery.SourceFileLoader("thinksmart_setup", os.path.join(ROOTFS, "usr/local/sbin",
                                                                                "thinksmart-setup"))
_spec = importlib.util.spec_from_loader("thinksmart_setup", _loader)
ts = importlib.util.module_from_spec(_spec)
_loader.exec_module(ts)
ts.log = lambda msg: None

REAL = os.environ.get("THINKSMART_TEST_SYSTEM") == "1" and os.geteuid() == 0
for_real = unittest.skipUnless(REAL, "changes the system: only in a container, see the first lines of this file")


class NetworkManager:
    """nmcli, as far as the setup uses it: the profiles, the file each one is in, the network the device is on."""

    SECTIONS = {"wifi": "802-11-wireless", "wifi-security": "802-11-wireless-security"}
    ETC, RUN = "/etc/NetworkManager/system-connections/", "/run/NetworkManager/system-connections/"

    def __init__(self, around):
        self.around = around                # {ssid: (security as nmcli writes it, password)}
        self.profiles, self.on, self.cannot_save = {}, None, False

    def saved(self, uuid, ssid, **more):
        """A profile that is there already."""
        self.profiles[uuid] = {"file": self.ETC + ssid, "type": "802-11-wireless", "connection.id": ssid,
                               "802-11-wireless.ssid": ssid, "802-11-wireless.mode": "infrastructure",
                               "802-11-wireless-security.key-mgmt": "wpa-psk",
                               "802-11-wireless-security.psk": self.around.get(ssid, ("", ""))[1],
                               **{k.replace("__", "."): v for k, v in more.items()}}

    def __call__(self, *cmd, timeout=30, input_=None):
        words, fields = list(cmd), []
        assert words.pop(0) == "nmcli", cmd
        while words[0].startswith("-"):
            option = words.pop(0)
            if option in ("-f", "-g"):
                fields = words.pop(0).split(",")
            elif option == "--wait":
                words.pop(0)
        what, args = " ".join(words[:2]), words[2:]
        if what == "connection show" and args in ([], ["--active"]):
            rows = [{"UUID": u, "TYPE": p["type"], "NAME": p["connection.id"], "FILENAME": p["file"]}
                    for u, p in self.profiles.items() if not args or u == self.on]
            return 0, "".join(":".join(row[f].replace(":", "\\:") for f in fields) + "\n" for row in rows), ""
        if what == "device wifi":
            on = self.profiles[self.on]["802-11-wireless.ssid"] if self.on else None
            return 0, "".join(f"{'yes' if ssid == on else 'no'}:{security}\n"
                              for ssid, (security, _) in self.around.items()), ""
        if what == "connection load":
            return self.load(args[0])
        uuid = next((u for u, p in self.profiles.items() if p["connection.id"] == args[1]), None) \
            if args[0] == "id" else args[0]
        if uuid not in self.profiles:
            return 10, "", f"Error: unknown connection '{args[-1]}'."
        return getattr(self, what.split()[1])(uuid, self.profiles[uuid], fields, args[1:])

    def load(self, path):
        ini = configparser.RawConfigParser()
        ini.read(path)
        p = {"file": self.RUN + os.path.basename(path), "type": "802-11-wireless"}
        for section in ini.sections():
            p.update({f"{self.SECTIONS.get(section, section)}.{k}": v for k, v in ini[section].items()})
        self.profiles[p.pop("connection.uuid")] = p
        return 0, "", ""

    def show(self, uuid, p, fields, args):
        return 0, "".join(f"{f}:{p.get(f, '')}\n" for f in fields), ""

    def up(self, uuid, p, fields, args):
        security, password = self.around.get(p["802-11-wireless.ssid"], (None, None))
        if security is None:
            return 4, "", "Error: Connection activation failed: The Wi-Fi network could not be found"
        if password != p.get("802-11-wireless-security.psk", "") or \
                p.get("802-11-wireless-security.key-mgmt") not in (("wpa-psk", "sae") if password else (None,)):
            return 4, "", "Error: Connection activation failed: Secrets were required, but not provided"
        self.on = uuid
        return 0, "", ""

    def down(self, uuid, p, fields, args):
        self.on = None
        return 0, "", ""

    def delete(self, uuid, p, fields, args):
        del self.profiles[uuid]
        self.on = None if self.on == uuid else self.on
        return 0, "", ""

    def modify(self, uuid, p, fields, args):
        if self.cannot_save:
            return 1, "", "Error: Failed to modify connection: No space left on device"
        p.update(zip(args[::2], args[1::2]), file=self.ETC + p["802-11-wireless.ssid"])
        return 0, "", ""


class Networks(unittest.TestCase):
    AROUND = {"Home": ("WPA2", "correct horse"), "Old": ("WPA2", "battery staple"), "Cafe": ("", "")}

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        run = mock.patch.object(ts, "NM_RUN", tmp.name)
        run.start()
        self.addCleanup(run.stop)
        self.s, self.nm = ts.NmSystem(), NetworkManager(dict(self.AROUND))
        self.s.run = self.nm

    def join(self, ssid, psk, mac=""):
        return self.s.join("wlan0", {"ssid": ssid, "psk": psk, "hidden": False}, mac)

    def names(self):
        return sorted(p["connection.id"] for p in self.nm.profiles.values())

    def test_a_network_that_works_is_there_after_a_restart(self):
        self.nm.saved("u-old", "Old")
        self.nm.saved("u-same", "Home", connection__id="wifi")        # its password was another one
        self.assertEqual(self.join("Home", "correct horse"), (True, ""))
        self.assertEqual(self.names(), ["Home", "Old"])               # the older one of the same network is gone
        p = self.nm.profiles[self.nm.on]
        for what, want in (("file", self.nm.ETC + "Home"), ("802-11-wireless.ssid", "Home"),
                           ("connection.autoconnect", "yes"), ("connection.autoconnect-priority", "100"),
                           ("connection.interface-name", ""), ("802-11-wireless-security.psk", "correct horse")):
            self.assertEqual(p[what], want, what)
        # 0 is "for ever": with two saved networks the other one would never be tried
        self.assertNotEqual(p.get("connection.autoconnect-retries"), "0")

    def test_a_network_that_does_not_work_leaves_nothing(self):
        self.nm.saved("u-old", "Old")
        self.nm.on = "u-old"
        for ssid, psk, why in (("Home", "wrong horse", "wrong password"), ("Hom", "correct horse", "was not found")):
            ok, reason = self.join(ssid, psk)
            self.assertFalse(ok)
            self.assertIn(why, reason)
            self.assertEqual(self.names(), ["Old"])
        self.nm.on = None
        self.s.reconnect("u-old")                                     # and the device goes back to where it was
        self.assertEqual(self.nm.on, "u-old")

    def test_a_network_that_cannot_be_saved(self):
        self.nm.cannot_save = True
        ok, reason = self.join("Home", "correct horse")
        self.assertFalse(ok)
        self.assertIn("No space left", reason)
        self.assertEqual((self.names(), self.nm.on), ([], None))      # not one that is gone at the next start

    def test_the_kind_of_security(self):
        """Only a network that is WPA3 alone needs another profile: NetworkManager would not join it by itself."""
        for security, want in (("WPA2", "wpa-psk"), ("WPA1 WPA2", "wpa-psk"), ("WPA2 WPA3", "wpa-psk"),
                               ("WPA3", "sae")):
            with self.subTest(security):
                self.nm.around["Home"] = (security, "correct horse")
                self.assertTrue(self.join("Home", "correct horse")[0])
                self.assertEqual(self.nm.profiles[self.nm.on]["802-11-wireless-security.key-mgmt"], want)
        self.assertTrue(self.join("Cafe", "")[0])
        self.assertNotIn("802-11-wireless-security.key-mgmt", self.nm.profiles[self.nm.on])

    def test_the_saved_networks(self):
        mac = ":".join(["02", "11", "22", "33", "44", "55"])
        self.nm.saved("u-1", "My:Net", **{"802-11-wireless__cloned-mac-address": mac})
        self.nm.saved("u-2", "Mine", **{"802-11-wireless__mode": "ap"})
        self.nm.saved("u-3", "thinksmart-setup-try")
        self.nm.saved("u-4", "Cable", type="802-3-ethernet")
        self.nm.saved("u-5", "Home", **{"802-11-wireless__cloned-mac-address": "stable"})
        self.assertEqual(self.s.client_profiles(), [{"uuid": "u-1", "name": "My:Net", "ssid": "My:Net", "mac": mac},
                                                    {"uuid": "u-5", "name": "Home", "ssid": "Home", "mac": ""}])


@for_real
class Logins(unittest.TestCase):
    """What the last step promises: the person gets in over ssh, and sudo asks for nothing."""

    PASSWORD = "correct horse"

    @classmethod
    def setUpClass(cls):
        shutil.copy(os.path.join(ROOTFS, "etc/ssh/sshd_config.d/thinksmart.conf"), "/etc/ssh/sshd_config.d/")
        os.makedirs("/run/sshd", exist_ok=True)
        subprocess.run(["ssh-keygen", "-A"], check=True, capture_output=True)
        tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(tmp.cleanup)
        cls.key = os.path.join(tmp.name, "key")
        subprocess.run(["ssh-keygen", "-q", "-t", "ed25519", "-N", "", "-C", "me@laptop", "-f", cls.key], check=True)
        with open(cls.key + ".pub") as f:
            cls.pub = f.read().strip()

    def setUp(self):
        self.s = ts.NmSystem()
        self.assertTrue(self.s.needs_login(), "somebody can log in to this container")

    def tearDown(self):
        for name in ("alex", "sam"):
            subprocess.run(["userdel", name], capture_output=True)
            shutil.rmtree("/home/" + name, ignore_errors=True)
            for path in (f"/etc/sudoers.d/010_{name}-nopasswd", ts.SSHD_PASSWORD_CONF, "/root/.ssh/authorized_keys"):
                if os.path.exists(path):
                    os.unlink(path)

    def ssh(self, user, password=None, command="sudo -n id -un"):
        """What the command says, over the image's sshd (no port: ssh talks to it through a pipe). None: no way in."""
        with tempfile.NamedTemporaryFile("w", suffix=".sh", delete=False) as ask:
            ask.write(f"#!/bin/sh\necho '{password}'\n")
        os.chmod(ask.name, 0o700)
        self.addCleanup(os.unlink, ask.name)
        how = ["-i", self.key, "-o", "BatchMode=yes"] if password is None else \
            ["-o", "PubkeyAuthentication=no", "-o", "NumberOfPasswordPrompts=1"]
        r = subprocess.run(["ssh", "-q", "-F", "none", "-o", "ProxyCommand=/usr/sbin/sshd -i",
                            "-o", "StrictHostKeyChecking=no", "-o", "UserKnownHostsFile=/dev/null", *how,
                            user + "@device", command], text=True, capture_output=True, stdin=subprocess.DEVNULL,
                           env=dict(os.environ, SSH_ASKPASS=ask.name, SSH_ASKPASS_REQUIRE="force"), timeout=60)
        return None if r.returncode == 255 else (r.stdout + r.stderr).strip()

    def test_a_password(self):
        self.s.add_account("alex", self.PASSWORD)
        self.assertFalse(self.s.needs_login())
        self.assertEqual(self.ssh("alex", self.PASSWORD), "root")
        self.assertIsNone(self.ssh("alex", "wrong horse"))
        self.assertIsNone(self.ssh("root", self.PASSWORD))
        self.s.add_account("sam", self.PASSWORD + "2")                # the setup opened again, for another person
        self.assertEqual(self.ssh("sam", self.PASSWORD + "2"), "root")

    def test_keys(self):
        self.s.add_account("alex", "")
        self.assertTrue(self.s.needs_login())                         # not yet
        self.s.add_ssh_key(self.pub, "alex")
        self.assertFalse(self.s.needs_login())
        self.assertEqual(self.ssh("alex"), "root")
        self.assertEqual(self.ssh("alex", command="stat -c '%U %a' ~ ~/.ssh ~/.ssh/authorized_keys"),
                         "alex 700\nalex 700\nalex 600")
        self.assertIsNone(self.ssh("alex", self.PASSWORD))            # no password was chosen: sshd takes keys only
        path = "/home/alex/.ssh/authorized_keys"
        with open(path, "w") as f:
            f.write("ssh-ed25519 AAAA another")                       # by hand, without the end of the line
        self.s.add_ssh_key(self.pub, "alex")
        self.s.add_ssh_key(self.pub, "alex")
        with open(path) as f:
            self.assertEqual(f.read(), f"ssh-ed25519 AAAA another\n{self.pub}\n")

    def test_a_login_made_again(self):
        """The power went while it was being made, and the setup opened again: the account is there, the rest is not."""
        def nothing_else():
            shutil.rmtree("/home/alex")

        def empty_files():
            open("/etc/sudoers.d/010_alex-nopasswd", "w").close()
            os.makedirs("/home/alex/.ssh")
            open("/home/alex/.ssh/authorized_keys", "w").close()

        def home_of_root():
            os.chown("/home/alex", 0, 0)
        for halfway in (nothing_else, empty_files, home_of_root):
            with self.subTest(halfway.__name__):
                self.tearDown()
                subprocess.run(["useradd", "--create-home", "--shell", "/bin/bash", "alex"], check=True)
                halfway()
                self.s.add_account("alex", "")
                self.s.add_ssh_key(self.pub, "alex")
                self.assertEqual(self.ssh("alex", command="touch ~/mine && sudo -n id -un"), "root")

    def test_an_account_that_was_there_keeps_its_sudo(self):
        """A guest without sudo gets the new password or key, and nothing else."""
        subprocess.run(["useradd", "--create-home", "--shell", "/bin/bash", "alex"], check=True)
        subprocess.run(["chpasswd"], input="alex:before-this\n", text=True, check=True)
        self.s.add_account("alex", "")
        self.s.add_ssh_key(self.pub, "alex")
        self.assertEqual(self.ssh("alex", command="id -un"), "alex")
        self.assertFalse(os.path.exists("/etc/sudoers.d/010_alex-nopasswd"))

    def test_who_can_log_in(self):
        os.makedirs("/root/.ssh", mode=0o700, exist_ok=True)
        for text, nobody in (("", True), (f"# {self.pub}\n", True), (self.pub + "\n", False)):
            with open("/root/.ssh/authorized_keys", "w") as f:
                f.write(text)
            self.assertEqual((self.s.needs_login(), self.s.root_logs_in()), (nobody, not nobody), text)
            self.assertEqual(self.ssh("root", command="id -un"), None if nobody else "root")
        os.unlink("/root/.ssh/authorized_keys")
        self.s.add_account("alex", "")
        self.s.add_ssh_key(self.pub, "alex")
        subprocess.run(["userdel", "alex"], check=True)               # his home stays, with the key in it
        self.assertTrue(self.s.needs_login())

    def test_a_setup_cut_short_opens_again(self):
        """The note of the setup and the script of the boot that looks for it."""
        needed = os.path.join(ROOTFS, "usr/local/sbin/thinksmart-setup-needed")
        path = "/etc/NetworkManager/system-connections/home.nmconnection"
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "w") as f:
            f.write(ts.client_keyfile({"ssid": "Home", "psk": "correct horse", "hidden": False}, "Home", "u-1", ""))
        self.addCleanup(os.unlink, path)
        for note, opens in ((False, False), (True, True), (False, False)):
            self.s.mark_unfinished(note)
            self.assertEqual(subprocess.run(["sh", needed], capture_output=True).returncode == 0, opens)


def ip(*args):
    subprocess.run(["ip", *args], check=True)


def frame(src, dst, proto, sport, dport, macs):
    """An Ethernet frame with a UDP datagram, or with the TCP segment that opens a connection."""
    def checksum(data):
        n = sum(struct.unpack(f">{len(data) // 2}H", data))
        n = (n >> 16) + (n & 0xffff)
        return ~(n + (n >> 16)) & 0xffff
    ends = socket.inet_aton(src) + socket.inet_aton(dst)
    if proto == socket.IPPROTO_UDP:
        body = struct.pack(">4H", sport, dport, 12, 0) + b"ping"
    else:
        body = struct.pack(">2H2I4H", sport, dport, 1, 0, 0x5002, 1024, 0, 0)
        body = body[:16] + struct.pack(">H", checksum(ends + struct.pack(">2H", proto, len(body)) + body)) + body[18:]
    head = struct.pack(">2H2H2BH", 0x4500, 20 + len(body), 1, 0, 64, proto, 0) + ends
    head = head[:10] + struct.pack(">H", checksum(head)) + head[12:]
    return macs + b"\x08\x00" + head + body


@for_real
class Doors(unittest.TestCase):
    """The image's firewall with the setup's rules, and somebody who knocks from each side: a phone on the setup network
    (ap0) and a computer in the home (wlan0). Each is the far end of a virtual cable, its packets written by hand."""

    CONF = "/etc/nftables.conf"
    PORTS = (22, 53, 80, 8080)
    AP, PHONE = ts.AP_ADDR, ts.AP_ADDR + "0"
    LAPTOP, DEVICE, ELSEWHERE = "198.51.100.2", "198.51.100.1", "203.0.113.9"
    SPORTS = itertools.count(random.randrange(20000, 60000))          # the firewall remembers the ones of before

    @classmethod
    def setUpClass(cls):
        with open(os.path.join(ROOTFS, "etc/nftables.conf.in")) as f:
            text = f.read()
        for name, value in (("LAN_V4", "{ 198.51.100.0/24, 10.0.0.0/8 }"), ("LAN_V6", "{ fc00::/7, fe80::/10 }"),
                            ("LAN_TCP_PORTS", "{ 22 }")):         # the setup's addresses are in the LAN's: 10.0.0.0/8
            text = text.replace(f"@{name}@", value)
        with open(cls.CONF, "w") as f:
            f.write(text)
        os.makedirs("/etc/nftables.d", exist_ok=True)
        with open("/etc/nftables.d/app.nft", "w") as f:               # an application with a page of its own
            f.write("ip saddr $LAN_V4 tcp dport 80 accept\n")
        cls.wires = {}
        for dev, wire, addr, theirs in (("ap0", "phone", cls.AP, [cls.PHONE]),
                                        ("wlan0", "home", cls.DEVICE, [cls.LAPTOP, cls.ELSEWHERE])):
            ip("link", "add", dev, "type", "veth", "peer", "name", wire)
            cls.addClassCleanup(ip, "link", "del", dev)
            ip("addr", "add", addr + "/24", "dev", dev)
            macs = []
            for name in (dev, wire):
                ip("link", "set", name, "up")
                with open(f"/sys/class/net/{name}/address") as f:
                    macs.append(f.read().strip())
            for a in theirs:
                ip("neigh", "replace", a, "lladdr", macs[1], "dev", dev)
            s = socket.socket(socket.AF_PACKET, socket.SOCK_RAW, socket.htons(0x0800))
            cls.addClassCleanup(s.close)
            s.bind((wire, 0))
            s.settimeout(0.1)
            cls.wires[wire] = s, bytes.fromhex("".join(macs).replace(":", ""))
        ip("route", "add", "203.0.113.0/24", "dev", "wlan0")
        cls.udp = {}
        for port in cls.PORTS:
            t = socket.create_server(("0.0.0.0", port))
            cls.addClassCleanup(t.close)
        for port in (53, 67, 5353):
            cls.udp[port] = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
            cls.udp[port].bind(("0.0.0.0", port))
            cls.udp[port].settimeout(0.3)
            cls.addClassCleanup(cls.udp[port].close)

    def setUp(self):
        self.s = ts.NmSystem()
        self.reload()

    def reload(self):
        subprocess.run(["nft", "-f", self.CONF], check=True)
        subprocess.run(["nft", "delete", "table", "inet", "thinksmart_setup"], capture_output=True)

    def knock(self, wire, src, dst, port):
        """What comes back: "open", "refused" or "" (nothing at all)."""
        s, macs = self.wires[wire]
        sport = next(self.SPORTS)
        s.send(frame(src, dst, socket.IPPROTO_TCP, sport, port, macs))
        end = time.monotonic() + 0.3
        while time.monotonic() < end:
            try:
                p = s.recv(2048)[14:]
            except TimeoutError:
                continue
            if p[9] == socket.IPPROTO_TCP and p[20:24] == struct.pack(">2H", port, sport):
                return "open" if p[33] & 0x02 else "refused"
        return ""

    def tcp(self, wire, src, dst):
        return {port: self.knock(wire, src, dst, port) for port in self.PORTS}

    def hears(self, wire, src, dst, port):
        s, macs = self.wires[wire]
        s.send(frame(src, dst, socket.IPPROTO_UDP, 40000, port, macs))
        try:
            return bool(self.udp[port].recv(100))
        except TimeoutError:
            return False

    def passes(self, wire, src, other, dst):
        """Whether a packet that is for the other network comes out there."""
        s, macs = self.wires[wire]
        s.send(frame(src, dst, socket.IPPROTO_UDP, 40000, 9, macs))
        end = time.monotonic() + 0.3
        while time.monotonic() < end:
            try:
                if self.wires[other][0].recv(2048)[26:34] == socket.inet_aton(src) + socket.inet_aton(dst):
                    return True
            except TimeoutError:
                pass
        return False

    def test_while_the_setup_is_open(self):
        self.s.firewall(True)
        self.s.firewall(True)                                         # again, after a restart of the access point
        self.assertEqual(self.tcp("phone", self.PHONE, self.AP), {22: "", 53: "open", 80: "open", 8080: ""})
        self.assertEqual(self.tcp("phone", self.PHONE, self.DEVICE), dict.fromkeys(self.PORTS, ""))
        self.assertEqual([p for p in self.udp if self.hears("phone", self.PHONE, self.AP, p)], [53, 67])
        # the home: as before, and the page of the setup is not for it
        self.assertEqual(self.tcp("home", self.LAPTOP, self.DEVICE), {22: "open", 53: "", 80: "open", 8080: ""})
        self.assertEqual(self.knock("home", self.LAPTOP, self.AP, 80), "")
        self.assertTrue(self.hears("home", self.LAPTOP, self.DEVICE, 5353))

    def test_nothing_passes_from_one_network_to_the_other(self):
        subprocess.run(["nft", "flush", "ruleset"], check=True)
        there, back = ("phone", self.PHONE, "home", self.LAPTOP), ("home", self.LAPTOP, "phone", self.PHONE)
        if not self.passes(*there):
            self.skipTest("this container does not forward packets (--sysctl net.ipv4.ip_forward=1)")
        self.assertTrue(self.passes(*back))
        # a system whose own forward chain lets everything through, as NetworkManager's does for its shared networks
        subprocess.run(["nft", "-f", "-"], check=True, text=True, input="""table inet filter {
            chain setup { }
            chain forward { type filter hook forward priority filter; policy accept; }
        }""")
        self.s.firewall(True)
        self.assertFalse(self.passes(*there))
        self.assertFalse(self.passes(*back))

    def test_when_the_setup_is_closed(self):
        self.s.firewall(True)
        self.s.firewall(False)
        self.assertEqual(self.tcp("phone", self.PHONE, self.AP), dict.fromkeys(self.PORTS, ""))
        self.assertEqual(self.tcp("home", self.LAPTOP, self.DEVICE), {22: "open", 53: "", 80: "open", 8080: ""})
        # an ssh from elsewhere (a public IPv6 address of the home, for one) goes on at once
        self.assertEqual(self.tcp("home", self.ELSEWHERE, self.DEVICE), {22: "refused", 53: "", 80: "", 8080: ""})

    def test_a_reload_takes_the_rules_away_and_it_is_noticed(self):
        run = self.s.run
        self.s.run = lambda *cmd, **kw: (0, ts.AP_CON + "\n", "") if cmd[0] == "nmcli" else run(*cmd, **kw)
        self.s.firewall(True)
        self.assertTrue(self.s.ap_alive())
        self.reload()                                                 # an application's installer
        self.assertFalse(self.s.ap_alive())

    def test_an_image_without_the_chain(self):
        subprocess.run(["nft", "-f", "-"], check=True, text=True, input="""flush ruleset
            table inet filter {
                chain input { type filter hook input priority filter; policy drop; tcp dport 22 accept; }
            }""")
        self.s.firewall(True)
        self.assertEqual(self.tcp("phone", self.PHONE, self.AP), {22: "", 53: "open", 80: "open", 8080: ""})


@for_real
class Presence(unittest.TestCase):
    """Who is on the setup network, for a Wi-Fi driver that cannot say (there is no iw here): the kernel's neighbours."""

    PHONE, MAC = ts.AP_ADDR + "0", bytes.fromhex("020000000001")

    def test_a_silent_phone_is_there_until_it_does_not_answer(self):
        ip("link", "add", "ap0", "type", "veth", "peer", "name", "phone")
        self.addCleanup(ip, "link", "del", "ap0")
        ip("addr", "add", ts.AP_ADDR + "/24", "dev", "ap0")
        for name in ("ap0", "phone"):
            ip("link", "set", name, "up")
        wire = socket.socket(socket.AF_PACKET, socket.SOCK_RAW, socket.htons(0x0806))
        self.addCleanup(wire.close)
        wire.bind(("phone", 0))
        wire.settimeout(0.1)

        def arp(op, to):
            return to + self.MAC + struct.pack(">HHHBBH", 0x0806, 1, 0x0800, 6, 4, op) + self.MAC + \
                socket.inet_aton(self.PHONE) + to + socket.inet_aton(ts.AP_ADDR)

        def seen(seconds, answers):
            """What ap_clients says, asked every second, for so long or until it is nobody. The phone sends nothing by
            itself."""
            said, end, at = [], time.monotonic() + seconds, 0
            while time.monotonic() < end and said[-3:] != [0, 0, 0]:
                if time.monotonic() >= at:
                    said.append(system.ap_clients())
                    at = time.monotonic() + 1
                try:
                    asked = wire.recv(100)
                except TimeoutError:
                    continue
                if answers and asked[20:22] == b"\0\1" and asked[38:42] == socket.inet_aton(self.PHONE):
                    wire.send(arp(2, asked[6:12]))
            return said
        system = ts.NmSystem()
        self.assertEqual(system.ap_clients(), 0)
        wire.send(arp(1, b"\xff" * 6))                                # it joins, and asks for the device
        time.sleep(0.2)
        self.assertEqual(set(seen(12, True)), {1})
        said = seen(70, False)                                        # it has gone
        self.assertEqual((said[0], said[-1], sorted(said, reverse=True)), (1, 0, said))


@for_real
class Names(unittest.TestCase):
    """The setup network's DNS: dnsmasq with the image's file, as NetworkManager starts it, and a router behind it."""

    def test_every_name_is_the_device_and_nothing_else_is_asked(self):
        router = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        router.bind(("127.0.0.2", 53))
        router.settimeout(0.2)
        self.addCleanup(router.close)
        with tempfile.NamedTemporaryFile("w", delete=False) as resolv:
            resolv.write("nameserver 127.0.0.2\n")
        os.chmod(resolv.name, 0o644)
        self.addCleanup(os.unlink, resolv.name)
        p = subprocess.Popen(["dnsmasq", "--conf-file=/dev/null", "--no-hosts", "--keep-in-foreground",
                              "--strict-order", "--bind-interfaces", "--listen-address=127.0.0.1", "--port=5300",
                              "--resolv-file=" + resolv.name,
                              "--conf-dir=" + os.path.join(ROOTFS, "etc/NetworkManager/dnsmasq-shared.d")],
                             stderr=subprocess.DEVNULL)
        self.addCleanup(p.wait)
        self.addCleanup(p.kill)

        def ask(kind):
            q = struct.pack(">6H", 7, 0x100, 1, 0, 0, 0) + b"\7example\3org\0" + struct.pack(">2H", kind, 1)
            for _ in range(50):
                with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s:
                    s.settimeout(0.5)
                    s.connect(("127.0.0.1", 5300))
                    try:
                        s.send(q)
                        return s.recv(512)
                    except ConnectionRefusedError:                    # it is still starting
                        time.sleep(0.1)
                    except TimeoutError:
                        return b""
        self.assertTrue(ask(1).endswith(socket.inet_aton(ts.AP_ADDR)))
        for kind in (16, 15, 12, 28, 65):                             # TXT, MX, PTR, AAAA, HTTPS
            ask(kind)
        with self.assertRaises(TimeoutError):
            router.recv(512)


@for_real
class WebServer(unittest.TestCase):
    def test_it_is_nobody_and_answers(self):
        lsock = ts.listen_socket()                                    # the address comes with the access point
        ours, theirs = socket.socketpair(socket.AF_UNIX, socket.SOCK_SEQPACKET)
        pid = os.fork()
        if pid == 0:
            try:
                ts.web_child(lsock, theirs, b"the page")
            finally:
                os._exit(1)
        self.addCleanup(os.waitpid, pid, 0)
        self.addCleanup(os.kill, pid, signal.SIGKILL)
        for s in (lsock, ours, theirs):
            self.addCleanup(s.close)
        ip("addr", "add", ts.AP_ADDR + "/32", "dev", "lo")
        self.addCleanup(ip, "addr", "del", ts.AP_ADDR + "/32", "dev", "lo")

        def get(headers):
            c = http.client.HTTPConnection(ts.AP_ADDR, 80, timeout=10)
            c.request("GET", "/", headers=headers)
            r = c.getresponse()
            return r.status, r.read()
        self.assertEqual(get({}), (200, b"the page"))
        with open(f"/proc/{pid}/status") as f:
            status = dict(line.split(":", 1) for line in f)
        self.assertEqual((status["Uid"].split(), status["Gid"].split(), status["Groups"].split()),
                         (["65534"] * 4, ["65534"] * 4, []))
        # a stranger's connections cannot fill the memory with headers
        self.assertEqual(get({f"x-{n}": "x" for n in range(60)})[0], 431)
        self.assertEqual(get({"x": "x" * 5000})[0], 431)
