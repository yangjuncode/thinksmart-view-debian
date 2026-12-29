# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 Andrea Mattera
"""Pieces of the scripts that build the image, taken from the files as they are and run on their own: no root, no
network, no device."""
import hashlib
import os
import re
import shutil
import subprocess
import sys
import tempfile
import unittest

IMAGE = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def read(name):
    with open(os.path.join(IMAGE, name), encoding="utf-8") as f:
        return f.read()


def piece(script, pattern):
    """The only piece of the script that the pattern finds."""
    found = re.findall(pattern, read(script), re.M | re.S)
    if len(found) != 1:
        raise AssertionError(f"{script}: {len(found)} pieces like {pattern}")
    return found[0] + "\n"


def function(script, name):
    return piece(script, rf"^{name}\(\) \{{(?:[^\n]*\}}|.*?\n\}})$")


@unittest.skipUnless(sys.platform == "linux", "realpath -m, /proc/mounts")
class Mounts(unittest.TestCase):
    """The chroot holds this machine's /dev. Whatever the name of WORK_DIR, it is unmounted before the chroot is
    deleted, and if it cannot be, nothing is deleted."""

    # umount as root would do it: the line leaves the list, unless something holds it
    UMOUNT = r"""umount() {
    echo "$2" >> "$D/unmounted"
    [ ! -e "$D/busy" ] || return 0
    p=${2// /\\040}
    grep -vF " $p " "$D/mounts" > "$D/left" || true
    cat "$D/left" > "$D/mounts"
}
"""

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.d = os.path.realpath(tmp.name)

    def mounts(self, *paths):
        lines = "".join("udev {} devtmpfs rw 0 0\n".format(p.replace(" ", "\\040")) for p in paths)
        with open(os.path.join(self.d, "mounts"), "w", encoding="utf-8") as f:
            f.write("proc /proc proc rw 0 0\n" + lines)

    def lines(self, name):
        with open(os.path.join(self.d, name), encoding="utf-8") as f:
            return f.read().splitlines()

    def run_with(self, script, work, last):
        """Runs `last` after the names and the functions of the script about its mounts."""
        names = re.findall(r"^[WRM]=[^\n]*$", read(script), re.M)
        funcs = [function(script, f) for f in ("mounted", "unmount_all")]
        if "remove_root" in last:
            funcs.append(function(script, "remove_root"))
        code = "\n".join(["set -eu", "LOOP1=; LOOP2=", *names, *funcs, self.UMOUNT, last])
        return subprocess.run(["bash", "-c", code.replace("/proc/mounts", '"$D/mounts"')], cwd=self.d, text=True,
                              env=dict(os.environ, D=self.d, WORK_DIR=work), capture_output=True)

    def work_dirs(self):
        """(WORK_DIR as somebody writes it, the name the kernel has for it)"""
        d = self.d
        os.makedirs(os.path.join(d, "disk", "build"))
        os.symlink(os.path.join(d, "disk"), os.path.join(d, "link"))
        return [(f"{d}/plain", f"{d}/plain"), (f"{d}/link/build", f"{d}/disk/build"),
                (f"{d}/build+v0.6", f"{d}/build+v0.6"), (f"{d}/slash/", f"{d}/slash"), ("relative", f"{d}/relative"),
                (f"{d}/two words", f"{d}/two words")]

    def test_everything_in_the_chroot_is_unmounted_and_nothing_else(self):
        for work, real in self.work_dirs():
            for script, root in (("build.sh", "chroot"), ("fetch-parts-mirror.sh", "apkroot")):
                with self.subTest(script=script, work=work):
                    self.mounts(f"{real}/{root}/dev", f"{real}/{root}/dev/pts", f"{real}x/{root}/dev",
                                f"{real}/{root}2/dev", "/dev")
                    with open(os.path.join(self.d, "unmounted"), "w", encoding="utf-8"):
                        pass
                    r = self.run_with(script, work, "unmount_all")
                    self.assertEqual((r.returncode, r.stderr), (0, ""))
                    self.assertEqual(self.lines("unmounted"), [f"{real}/{root}/dev/pts", f"{real}/{root}/dev"])

    def test_nothing_is_deleted_through_a_mount_that_stays(self):
        for script, root, delete in (("build.sh", "chroot", piece("build.sh", r'^unmount_all\nrm -rf [^\n]*"\$R"$')),
                                     ("fetch-parts-mirror.sh", "apkroot", "remove_root")):
            for busy in (True, False):
                with self.subTest(script=script, busy=busy):
                    dev = os.path.join(self.d, "work", root, "dev")
                    os.makedirs(dev, exist_ok=True)
                    with open(os.path.join(dev, "null"), "w", encoding="utf-8"):
                        pass
                    self.mounts(dev)
                    if busy:
                        with open(os.path.join(self.d, "busy"), "w", encoding="utf-8"):
                            pass
                    else:
                        os.unlink(os.path.join(self.d, "busy"))
                    r = self.run_with(script, os.path.join(self.d, "work"), delete)
                    self.assertEqual((r.returncode != 0, os.path.exists(f"{dev}/null")), (busy, busy), r.stderr)
                    if busy:
                        self.assertIn(dev, r.stderr)        # what to unmount by hand


class Signature(unittest.TestCase):
    """debootstrap downloads over http: without the Debian keys it only warns, and takes whatever comes."""

    # programs that write down what they are asked for; dpkg-query knows no package
    STUBS = """step() { :; }
dpkg-query() { return 1; }
apt-get() { echo "apt-get $*"; }
debootstrap() { echo "debootstrap $*"; return "$FAILS"; }
"""

    def run_piece(self, pattern, fails=0):
        code = "\n".join(["set -eu", self.STUBS, "R=/r; C=/c; DEBIAN_MIRROR=http://mirror",
                          piece("build.sh", pattern), "echo after"])
        return subprocess.run(["bash", "-c", code], env=dict(os.environ, FAILS=str(fails)), text=True,
                              capture_output=True)

    def test_the_debian_keys_are_installed_on_the_build_machine(self):
        r = self.run_piece(r"^missing=\n.*?^fi$")
        self.assertRegex(r.stdout, r"(?m)^apt-get install .* debian-archive-keyring gpgv ")

    def test_no_signature_no_image(self):
        pattern = r"^debootstrap .*?(?:\"\$DEBIAN_MIRROR\"|\n    exit 1; \})$"
        self.assertRegex(self.run_piece(pattern).stdout, r"^debootstrap --force-check-gpg .*\nafter\n$")
        r = self.run_piece(pattern, fails=1)
        self.assertEqual((r.returncode, "after" in r.stdout), (1, False))
        self.assertIn("/debian-archive-keyring_", r.stderr)         # what to do when its keys are too old


class Whole(unittest.TestCase):
    """What cannot be had, or cannot be written, stops the build."""

    def test_a_list_of_packages_that_does_not_come(self):
        updates = re.findall(r"^\s*in_chroot apt-get update .*$", read("build.sh"), re.M)
        self.assertEqual(len(updates), 2)
        for line in updates:
            self.assertIn("-o APT::Update::Error-Mode=any", line)       # apt-get update succeeds without

    @unittest.skipUnless(sys.platform == "linux", "GNU cp")
    def test_a_copy_that_fails(self):
        copy = piece("build.sh", r'^\(cd "\$R" && find [^\n]*$')
        for full in (False, True):
            with self.subTest(full=full), tempfile.TemporaryDirectory() as d:
                for path in ("R/boot", "R/etc", "R/usr", "M"):
                    os.makedirs(os.path.join(d, path))
                for path in ("R/boot/vmlinuz", "R/etc/fstab", "R/usr/file", "R/.hidden"):
                    with open(os.path.join(d, path), "w", encoding="utf-8") as f:
                        f.write("x")
                os.symlink("usr/bin", os.path.join(d, "R/bin"))
                if full:            # as good as a full disk: a file where the folder should go
                    with open(os.path.join(d, "M/usr"), "w", encoding="utf-8"):
                        pass
                r = subprocess.run(["bash", "-c", "set -eu\n" + copy + "echo after"], text=True, capture_output=True,
                                   env=dict(os.environ, R=os.path.join(d, "R"), M=os.path.join(d, "M")))
                self.assertEqual((r.returncode == 0, "after" in r.stdout), (not full, not full), r.stderr)
                if not full:
                    self.assertEqual(sorted(os.listdir(os.path.join(d, "M"))), [".hidden", "bin", "etc", "usr"])
                    self.assertTrue(os.path.islink(os.path.join(d, "M/bin")))


class Modules(unittest.TestCase):
    """The kernel refuses a module built for another one: the image would come out with a dead speaker, light sensor,
    video decoder or camera, and with "VERIFY OK"."""

    OURS = ["snd-soc-tas5782m.ko", "vcnl4000.ko", "venus-core.ko", "q6asm.ko", "q6asm-dai.ko", "s5kc505a.ko"]
    MAGIC = "vermagic={} SMP preempt mod_unload aarch64"

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.d = tmp.name

    def module(self, path, kernel="7.1.3-msm8953", more=""):
        path = os.path.join(self.d, path)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "wb") as f:
            f.write("\0".join(["\x7fELF", "parm=volume_mode:x", self.MAGIC.format(kernel), more, ""]).encode())

    def checks_of_build(self, camera):
        """Everything build.sh looks at before it begins."""
        for name in ("mesa-freedreno_1_arm64.deb", "boot.tar", "modules-7.1.3-msm8953.tar", "firmware.tar", "ucm.tar"):
            self.module(name)
        self.module("apq8053-lenovo-cd-18781y-camera.dtb")
        code = "\n".join(["set -eu", "id() { echo 0; }",
                          *re.findall(r"^(?:KVER|CAMERA_DTB)=.*$", read("build.sh"), re.M),
                          function("build.sh", "for_this_kernel"),
                          piece("build.sh", r"^MESA_DEB=.*?(?=^case \"\$GENERIC\" in$)"), "echo good"])
        env = dict(os.environ, P=self.d, REPO=os.path.dirname(IMAGE), WEB="0", AIRPLAY="0", CAMERA=camera, PACKAGES="")
        return subprocess.run(["bash", "-c", code], env=env, text=True, capture_output=True)

    def test_build(self):
        for name in self.OURS:
            self.module(name)
        r = self.checks_of_build("0")
        self.assertEqual((r.stdout, r.stderr), ("good\n", ""))
        for name in self.OURS:
            with self.subTest(name):
                self.module(name, kernel="6.12.0")
                r = self.checks_of_build("1" if name == "s5kc505a.ko" else "0")
                self.assertEqual((r.returncode, r.stdout), (1, ""))
                self.assertIn(f"/{name} is not built for 7.1.3-msm8953", r.stderr)
                self.module(name)
        for name in ("vcnl4000.ko", "venus-core.ko"):               # optional
            os.unlink(os.path.join(self.d, name))
        self.assertEqual(self.checks_of_build("0").stdout, "good\n")

    def test_verify(self):
        """The lines of verify.sh about each module, on a folder with the modules as they are in the image."""
        where = {"snd-soc-tas5782m.ko": "extra/", "vcnl4000.ko": "extra/", "s5kc505a.ko": "extra/",
                 "venus-core.ko": "kernel/drivers/media/platform/qcom/venus/",
                 "q6asm.ko": "kernel/sound/soc/qcom/qdsp6/", "q6asm-dai.ko": "kernel/sound/soc/qcom/qdsp6/"}
        code = "\n".join([*re.findall(r"^(?:KVER|Q|VENUS)=.*$", read("verify.sh"), re.M), "ERR=0",
                          *(function("verify.sh", f) for f in ("ok", "no", "for_this_kernel")),
                          piece("verify.sh", r'^for_this_kernel "\$MD/extra/snd-soc-tas5782m.ko"[^\n]*$'),
                          piece("verify.sh", r"^rebuilt=0$.*?^fi$"),
                          piece("verify.sh", r"^if grep -aqs 'intree=Y' \"\$VENUS\"; then$.*?^fi$"),
                          piece("verify.sh", r'^ *for_this_kernel "\$MD/extra/s5kc505a.ko"[^\n]*$'),
                          piece("verify.sh", r'^if \[ -e "\$MD/extra/vcnl4000.ko" \]; then$.*?^fi$')])

        def failed():
            out = subprocess.run(["bash", "-c", code], env=dict(os.environ, MD=self.d), text=True,
                                 capture_output=True).stdout
            return re.findall(r"^  FAIL  ([^ :]*).*vermagic", out, re.M), out

        for name in self.OURS:
            self.module(where[name] + name)
        self.assertEqual(failed()[0], [])
        for name in self.OURS:
            with self.subTest(name):
                self.module(where[name] + name, kernel="6.12.0")
                self.assertEqual(failed()[0], [name])
                self.module(where[name] + name)
        self.module(where["venus-core.ko"] + "venus-core.ko", more="intree=Y")      # the kernel package's: optional
        self.assertIn("  skip  kernel package's venus-core", failed()[1])


class Firewall(unittest.TestCase):
    """nftables.conf includes /etc/nftables.d by its full name: for the nft of the build machine that is a folder of the
    build machine. One wrong line there, and the device loads no rule at all."""

    # nft as far as it matters here: opens the files the rules include, and stops at a line it does not understand
    NFT = r"""nft() {
    local conf=$3 files
    [ "$conf" != - ] || conf=/dev/stdin
    files=$(sed -n 's/^[[:space:]]*include "\(.*\)"$/\1/p' "$conf")
    ! grep -Hn dprot $files
}
"""

    def test_the_rules_of_the_image(self):
        code = "\n".join(["ERR=0", self.NFT, *(function("verify.sh", f) for f in ("ok", "no", "nft_check")),
                          piece("verify.sh", r'^out=\$\(nft_check "\$V/etc/nftables.conf"\).*?(?=^grep )')])
        with tempfile.TemporaryDirectory() as d:
            os.makedirs(os.path.join(d, "etc/nftables.d"))
            with open(os.path.join(d, "etc/nftables.conf"), "w", encoding="utf-8") as f:
                f.write(read("rootfs/etc/nftables.conf.in"))
            for rule, good in (("tcp dport 8080 accept", True), ("tcp dprot 8080 accept", False)):
                with self.subTest(rule):
                    with open(os.path.join(d, "etc/nftables.d/app.nft"), "w", encoding="utf-8") as f:
                        f.write(rule + "\n")
                    out = subprocess.run(["bash", "-c", code], env=dict(os.environ, V=d), text=True,
                                         capture_output=True).stdout
                    self.assertEqual("FAIL" not in out, good, out)
                    self.assertEqual("        /etc/nftables.d/app.nft:1:" in out, not good, out)      # where it is


SBIN = os.environ.get("PATH", "") + ":/usr/sbin:/sbin"


@unittest.skipUnless(sys.platform == "linux" and shutil.which("mkfs.ext4", path=SBIN), "e2fsprogs")
class Repair(unittest.TestCase):
    """The hook of the initramfs. After it the initramfs runs e2fsck -p on the root file system, and with 4 or more it
    waits for a key for ever, on a black screen."""

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.d = tmp.name
        self.fs = os.path.join(self.d, "fs")
        self.kmsg = os.path.join(self.d, "kmsg")
        self.hook = os.path.join(self.d, "hook.sh")
        with open(self.hook, "w", encoding="utf-8") as f:
            f.write(read("initramfs/10-thinksmart-fsck.sh").replace("/dev/kmsg", self.kmsg))

    def tool(self, *cmd):
        return subprocess.run(cmd, env=dict(os.environ, PATH=SBIN), text=True, capture_output=True)

    def make(self, block=4096):
        """A small root file system, made like the image's."""
        os.makedirs(os.path.join(self.d, "tree/data"))
        for i in range(40):
            with open(os.path.join(self.d, "tree/data", str(i)), "w", encoding="utf-8") as f:
                f.write(f"file {i}\n")
        with open(self.fs, "wb") as f:
            f.truncate(16 << 20)
        r = self.tool("mkfs.ext4", "-q", "-b", str(block), "-O", "^metadata_csum",
                      "-d", os.path.join(self.d, "tree"), self.fs)
        self.assertEqual(r.returncode, 0, r.stderr)

    def debugfs(self, command):
        return self.tool("debugfs", "-w", "-R", command, self.fs).stdout

    def run_hook(self, path=SBIN, **env):
        """As the initramfs does; the hook never fails. What it says in the kernel log."""
        r = subprocess.run(["/bin/sh", self.hook], env=dict(env, PATH=path), text=True, capture_output=True)
        self.assertEqual(r.returncode, 0, r.stderr)
        if not os.path.exists(self.kmsg):
            return ""
        with open(self.kmsg, encoding="utf-8") as f:
            return f.read()

    def next_check(self):
        return self.tool("e2fsck", "-p", self.fs).returncode

    def test_a_healthy_disk_is_left_as_it_is(self):
        self.make()
        with open(self.fs, "rb") as f:
            before = f.read()
        self.assertEqual(self.run_hook(PMOS_ROOT=self.fs), "")
        with open(self.fs, "rb") as f:
            self.assertEqual(f.read(), before)

    def test_what_the_initramfs_would_repair_too(self):
        self.make()
        self.debugfs("freeb " + self.debugfs("blocks /data/7").split()[0])     # in use, but marked free
        self.debugfs("ssv state 2")                                         # "with errors", as the kernel marks it
        self.assertEqual(self.run_hook(PMOS_ROOT=self.fs), "")
        self.assertEqual(self.next_check(), 0)

    def test_what_stops_the_initramfs(self):
        self.make()
        block = int(self.debugfs("blocks /data").split()[0])
        with open(self.fs, "r+b") as f:                                     # the block with the names of the files
            f.seek(block * 4096)
            f.write(bytes(4096))
        damaged = os.path.join(self.d, "copy")
        shutil.copy(self.fs, damaged)
        self.assertEqual(self.tool("e2fsck", "-fp", damaged).returncode, 4)
        self.debugfs("ssv state 2")
        self.assertIn("e2fsck -fy: 1", self.run_hook(PMOS_ROOT=self.fs))
        self.assertEqual(self.next_check(), 0)
        self.assertEqual(len(re.findall(r"#\d+", self.debugfs("ls /lost+found"))), 40)     # the files are still there

    def test_the_copies_are_used_before_they_are_lost(self):
        """Damaged group descriptors: e2fsck -p writes them over their copies, and then there is no file left."""
        for damaged in (2,), (2, 8194):                     # 1 KB blocks: the descriptors, and their first copy
            with self.subTest(damaged=damaged):
                shutil.rmtree(os.path.join(self.d, "tree"), ignore_errors=True)
                self.make(1024)
                with open(self.fs, "r+b") as f:
                    for place in damaged:
                        f.seek(place * 1024)
                        f.write(bytes(1024))
                with open(self.fs, "rb") as f:
                    before = f.read()
                said = self.run_hook(PMOS_ROOT=self.fs)
                if len(damaged) == 1:
                    self.assertIn("repaired from its copies", said)
                    self.assertEqual(self.next_check(), 0)
                    for i in range(40):
                        self.assertEqual(self.debugfs(f"cat /data/{i}"), f"file {i}\n")
                else:
                    with open(self.fs, "rb") as f:
                        self.assertEqual(f.read(), before)                  # nothing to repair it from: hands off

    def test_nothing_that_goes_wrong_stops_the_boot(self):
        bin_ = os.path.join(self.d, "bin")
        os.makedirs(bin_)
        with open(self.fs, "w", encoding="utf-8"):
            pass
        self.assertEqual(self.run_hook(bin_, PMOS_ROOT=self.fs), "")         # no e2fsck
        calls = os.path.join(self.d, "calls")
        look = "-n -E journal_only"
        for name, text in (("e2fsck", 'echo "$*" >> "$CALLS"; exit "$E2FSCK"'),
                           ("blkid", 'if [ "$2" = 1-2 ]; then echo "$FS"; else exit 2; fi')):
            with open(os.path.join(bin_, name), "w", encoding="utf-8") as f:
                f.write(f"#!/bin/sh\n{text}\n")
            os.chmod(os.path.join(bin_, name), 0o755)
        for e2fsck, env, said in ((4, {"PMOS_ROOT": self.fs}, [look, "-p", "-fy"]),        # not even -y repairs it
                                  (8, {"PMOS_ROOT": self.fs}, [look, "-p"]),               # it cannot work: hands off
                                  (12, {"PMOS_ROOT": self.fs}, [look, "-p"]),
                                  (0, {"root_uuid": "1-2"}, [look, "-p"]),
                                  (0, {"root_uuid": "3-4"}, []),                           # no such disk
                                  (0, {"PMOS_ROOT": "/dev/none"}, []),
                                  (0, {}, [])):
            with self.subTest(e2fsck=e2fsck, **env):
                with open(calls, "w", encoding="utf-8"):
                    pass
                self.run_hook(bin_, CALLS=calls, E2FSCK=str(e2fsck), FS=self.fs, **env)
                with open(calls, encoding="utf-8") as f:
                    self.assertEqual(f.read().splitlines(), [f"{option} {self.fs}" for option in said])


@unittest.skipUnless(sys.platform == "linux", "truncate")
class Secrets(unittest.TestCase):
    """An image made from config.env holds the Wi-Fi password and the ssh host keys: at no moment can others read it."""

    def build(self, d, generic, verify="0"):
        """The end of build.sh; what `ls` says of the files while verify.sh and pigz work on them."""
        os.makedirs(os.path.join(d, "repo/image"))
        with open(os.path.join(d, "repo/image/verify.sh"), "w", encoding="utf-8") as f:
            f.write('ls -l "$1" >> "$SEEN"; exit "$VERIFY"\n')
        with open(os.path.join(d, "thinksmart-debian-1.img.gz.tmp"), "w", encoding="utf-8"):
            pass                                                    # left by a build that was interrupted
        code = "\n".join([piece("build.sh", r"^umask \d+$"), "set -eu; step() { :; }",
                          'pigz() { ls -l "$OUT"/*.img "$OUT"/*.tmp >> "$SEEN"; echo compressed; }',
                          piece("build.sh", r"^NAME=.*?(?=^sfdisk )"),
                          piece("build.sh", r'^step "verify"$.*?(?=^\(cd "\$OUT" && sha256sum)')])
        env = dict(os.environ, OUT=d, TODAY="1", GENERIC=generic, VERIFY=verify, SYSTEM_SECTORS="1",
                   REPO=os.path.join(d, "repo"), SEEN=os.path.join(d, "seen"))
        r = subprocess.run(["bash", "-c", code], env=env, text=True, capture_output=True)
        with open(os.path.join(d, "seen"), encoding="utf-8") as f:
            seen = [line.split()[0][:10] for line in f]
        return r, seen, {f: oct(os.stat(os.path.join(d, f)).st_mode & 0o777) for f in os.listdir(d) if ".img" in f}

    def test_with_the_settings_of_somebody(self):
        with tempfile.TemporaryDirectory() as d:
            r, seen, modes = self.build(d, "0")
            self.assertEqual((r.returncode, seen), (0, ["-rw-------"] * 3), r.stderr)
            self.assertEqual(modes, {"thinksmart-debian-1.img": "0o600", "thinksmart-debian-1.img.gz": "0o600"})

    def test_the_verification_fails(self):
        with tempfile.TemporaryDirectory() as d:
            r, seen, modes = self.build(d, "0", verify="1")
            self.assertEqual((r.returncode, seen), (1, ["-rw-------"]))
            self.assertEqual(modes, {"thinksmart-debian-1.img": "0o600"})

    def test_generic(self):
        with tempfile.TemporaryDirectory() as d:
            r, _, modes = self.build(d, "1")
            self.assertEqual(r.returncode, 0, r.stderr)
            for name in ("thinksmart-debian-generic-1.img", "thinksmart-debian-generic-1.img.gz"):
                self.assertEqual(modes[name], "0o644")


class Generic(unittest.TestCase):
    """The generic image: what is made at the first boot, and nothing that holds back what is installed afterwards."""

    def test_machine_id_and_presets(self):
        with tempfile.TemporaryDirectory() as d:
            os.makedirs(os.path.join(d, "etc/systemd"))
            code = "\n".join(["set -eu", 'in_chroot() { echo "$*"; }', "GENERIC=1", f"R={d}",
                              piece("build.sh", r'^if \[ "\$GENERIC" = 1 \]; then\n    # empty: .*?^fi$')])
            r = subprocess.run(["bash", "-c", code], text=True, capture_output=True)
            self.assertEqual((r.returncode, r.stdout), (0, "systemctl mask systemd-firstboot.service\n"), r.stderr)
            # as root PID 1 fills it in; "uninitialized" would also make it apply the presets
            self.assertEqual(os.stat(os.path.join(d, "etc/machine-id")).st_size, 0)
            check = "\n".join([function("verify.sh", "ok"), function("verify.sh", "no"), "ERR=0", f"V={d}",
                               piece("verify.sh", r'^    \[ -f "\$V/etc/machine-id" \].*?(?=^    st=)'),
                               piece("verify.sh", r'^    grep -rqs .\^disable .*?(?=^    psk=)')])

            def fails():
                return subprocess.run(["bash", "-c", check], text=True, capture_output=True).stdout.count("FAIL")
            self.assertEqual(fails(), 0)
            presets = os.path.join(d, "etc/systemd/system-preset")
            os.makedirs(presets)
            with open(os.path.join(presets, "00-some.preset"), "w", encoding="utf-8") as f:
                f.write("disable *\n")
            self.assertEqual(fails(), 1)
            with open(os.path.join(d, "etc/machine-id2"), "w", encoding="utf-8") as f:
                f.write("uninitialized\n")
            os.replace(os.path.join(d, "etc/machine-id2"), os.path.join(d, "etc/machine-id"))
            self.assertEqual(fails(), 2)

    def test_no_preset_against_every_service(self):
        for folder in ("rootfs", "rootfs-generic"):
            presets = os.path.join(IMAGE, folder, "etc/systemd/system-preset")
            for name in os.listdir(presets) if os.path.isdir(presets) else []:
                self.assertNotRegex(read(os.path.join(presets, name)), r"(?m)^disable \*")


@unittest.skipUnless(shutil.which("sha256sum"), "sha256sum")
class Download(unittest.TestCase):
    """build-wpe.sh fetches 50 MB from Debian: an interrupted download, or a version that Debian no longer keeps in its
    pool, must not need somebody who understands the script."""

    # the servers are folders; one that hangs up in the middle leaves half a file, like curl
    CURL = r"""curl() {
    echo "$4" >> asked
    [ -s "$4" ] || return 22
    [ ! -e "$SRV/hangs-up" ] || { head -c 100 "$4" > "$3"; return 18; }
    cp "$4" "$3"
}
"""

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.d = tmp.name
        for name in ("pool", "snapshot", "work"):
            os.mkdir(os.path.join(self.d, name))
        self.files = {"wpewebkit_9.orig.tar.xz": b"source " * 100, "wpewebkit_9-1.debian.tar.xz": b"debian " * 100}
        listed = "".join(f" {hashlib.sha256(c).hexdigest()} {len(c)} {n}\n" for n, c in self.files.items())
        dsc = f"Version: 9-1\nChecksums-Sha1:\n 00 1 a\nChecksums-Sha256:\n{listed}Files:\n 00 1 a\n"
        self.files["wpewebkit_9-1.dsc"] = dsc.encode()
        self.write("pool")

    def write(self, where, files=None):
        for name, content in (files or self.files).items():
            with open(os.path.join(self.d, where, name), "wb") as f:
                f.write(content)

    def fetch(self, dsc_sum=None):
        lines = piece("build-wpe.sh", r"^  POOL=.*?^    while read .*?done$")
        lines = re.sub(r"(?m)^  (POOL|SNAPSHOT)=.*$", lambda m: f"{m[1]}=$SRV/{m[1].lower()}", lines)
        code = "\n".join(["set -euo pipefail", self.CURL, "VER=9-1", lines])
        good = hashlib.sha256(self.files["wpewebkit_9-1.dsc"]).hexdigest()
        r = subprocess.run(["bash", "-c", code], cwd=os.path.join(self.d, "work"), text=True, capture_output=True,
                           env=dict(os.environ, SRV=self.d, SUM=good if dsc_sum is None else dsc_sum))
        got = {}
        for name in self.files:
            if os.path.exists(os.path.join(self.d, "work", name)):
                with open(os.path.join(self.d, "work", name), "rb") as f:
                    got[name] = f.read()
        return r, got

    def test_everything_once(self):
        for _ in range(2):
            r, got = self.fetch()
            self.assertEqual((r.returncode, got), (0, self.files), r.stderr)
        with open(os.path.join(self.d, "work/asked"), encoding="utf-8") as f:
            self.assertEqual(len(f.readlines()), 3)

    def test_interrupted(self):
        self.write("snapshot")
        self.write(".", {"hangs-up": b""})
        r, got = self.fetch()
        self.assertEqual((r.returncode, got), (18, {}))
        os.unlink(os.path.join(self.d, "hangs-up"))
        r, got = self.fetch()
        self.assertEqual((r.returncode, got), (0, self.files), r.stderr)

    def test_half_a_file_with_the_final_name(self):
        self.write("work", {"wpewebkit_9.orig.tar.xz": self.files["wpewebkit_9.orig.tar.xz"][:100]})
        r, got = self.fetch()
        self.assertEqual((r.returncode, got), (0, self.files), r.stderr)

    def test_no_longer_in_the_pool(self):
        self.write("snapshot")
        for name in self.files:
            os.unlink(os.path.join(self.d, "pool", name))
        r, got = self.fetch()
        self.assertEqual((r.returncode, got), (0, self.files), r.stderr)

    def test_other_contents(self):
        r, got = self.fetch(dsc_sum="0" * 64)
        self.assertEqual((r.returncode != 0, got), (True, {}))
        self.write("pool", {"wpewebkit_9.orig.tar.xz": b"something else"})
        r, got = self.fetch()
        self.assertNotEqual(r.returncode, 0)
        self.assertNotIn("wpewebkit_9.orig.tar.xz", got)
        # WPE_VERSION: no sum of its .dsc, the others from there
        self.write("pool")
        r, got = self.fetch(dsc_sum="")
        self.assertEqual((r.returncode, got), (0, self.files), r.stderr)


class Licences(unittest.TestCase):
    """THIRD-PARTY.md of the image sends the reader to licence texts next to it: they are there, and verify.sh knows."""

    def test_the_texts_it_names(self):
        docs = "rootfs/usr/share/doc/thinksmart"
        names = set(re.findall(r"`((?:LICENSE|NOTICE)\.[\w-]+)`", read(f"{docs}/THIRD-PARTY.md")))
        self.assertEqual(names, {n for n in os.listdir(os.path.join(IMAGE, docs)) if n != "THIRD-PARTY.md"})
        checked = piece("verify.sh", r"^for f in thinksmart/THIRD-PARTY.md .*?; do$")
        for name in names:
            self.assertIn(f"thinksmart/{name} ", checked)
        # the notices that ISC and BSD-3-Clause want kept, and the text after them
        for name, notices, text in (
                ("LICENSE.wireless-regdb", 3, "Permission to use, copy, modify, and/or distribute this software"),
                ("LICENSE.device-tree", 2, "Redistributions in binary form must reproduce the above copyright")):
            with self.subTest(name):
                licence = read(f"{docs}/{name}")
                self.assertEqual(len(re.findall(r"(?m)^Copyright \(c\) 20\d\d, \w", licence)), notices)
                self.assertIn(text, licence)


class Workflows(unittest.TestCase):
    """bash -e goes on after a command with ! in front, whatever it finds: such a check never fails."""

    def test_no_check_that_cannot_fail(self):
        for name in ("ci.yml", "release.yml"):
            self.assertNotRegex(read("../.github/workflows/" + name), r"(?m)^\s*(?:run: *)?!\s", name)

    def test_a_release_stays_a_draft(self):
        text = read("../.github/workflows/release.yml")
        self.assertIn("options=(--draft ", text)
        self.assertNotRegex(text, r"gh release (?!create )|--draft=false")
        jobs = re.split(r"(?m)^  (?=[a-z-]+:$)", text[text.index("\njobs:"):])
        self.assertEqual([j.split(":")[0] for j in jobs if "contents: write" in j], ["draft"])

    def test_llvm_in_the_mesa_package(self):
        checks = "\n".join(re.findall(r"^\s*if .*llvm.*$", read("../.github/workflows/ci.yml"), re.M))
        code = f'dpkg-deb() {{ echo "$DEPENDS"; }}\ndeb=x.deb\n{checks}\necho after'
        for files, depends, good in (("./usr/lib/libgallium.so", "libc6, libdrm2", True),
                                     ("./usr/lib/libLLVM.so.19.1", "libc6, libdrm2", False),
                                     ("./usr/lib/libgallium.so", "libc6, libllvm19", False)):
            with self.subTest(files=files, depends=depends), tempfile.TemporaryDirectory() as d:
                with open(os.path.join(d, "files.txt"), "w", encoding="utf-8") as f:
                    f.write(files + "\n")
                r = subprocess.run(["bash", "-eo", "pipefail", "-c", code], cwd=d, text=True, capture_output=True,
                                   env=dict(os.environ, DEPENDS=depends))
                self.assertEqual((r.returncode, "after" in r.stdout), (0, True) if good else (1, False))


if __name__ == "__main__":
    unittest.main()
