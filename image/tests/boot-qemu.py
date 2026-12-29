#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 Andrea Mattera
"""Starts a finished generic image in QEMU, as far as that goes without the device, and checks what it finds.

    image/tests/boot-qemu.py --kernel Image-qemu [--commit SHORT] thinksmart-debian-generic-*.img.gz

The disk is a GPT with a "system" partition that holds the image, as after the install; the initramfs and the kernel
command line are the image's own, read from its /boot as lk2nd does. The kernel is not: it is the device's source and
configuration plus virtio (qemu-kernel.sh), without the device's drivers, so nothing here says anything about sound,
screen, Wi-Fi or lk2nd. Nothing in the image is changed: the root shell comes from systemd.debug_shell on the kernel
command line, on a second console.

1. first start: the system comes up, only the sound service has failed (there is no card), /boot is mounted, the
   machine-id, the ssh host keys and the name are made; a package with a service is installed with apt (needs the
   network); it goes off cleanly and the file system is clean
2. second start: the same machine-id and keys, the service is there and runs
3. a copy with a directory of the root file system wiped: it is repaired at boot by itself, and says so in the journal

Needs qemu-system-aarch64, sfdisk, debugfs and e2fsck, about 5 GB of disk, no root. With /dev/kvm on an arm64 machine a
start takes half a minute; without (GitHub's runners) the processor is emulated and it takes some minutes. Known: in
1 or 2 starts in 100 the initramfs stands still for two minutes and goes on by itself (docs/releasing.md). The time
limits leave room for that, and it is reported when it happens, not counted as a failure.
"""
import argparse
import os
import re
import shutil
import signal
import socket
import subprocess
import sys
import tempfile
import time

SECTOR = 512
SYSTEM = 2048 * SECTOR                      # the "system" partition on the disk made here
BOOT, ROOT = SYSTEM + 2048 * SECTOR, SYSTEM + 499712 * SECTOR        # the two inside it, as image/build.sh makes them
SYSTEM_SECTORS = 14280671
MAY_FAIL = {"thinksmart-audio.service"}     # there is no sound card
STALL = 60                                  # seconds of the initramfs that only the known stall explains
os.environ["PATH"] += ":/usr/sbin:/sbin"
problems = []


def say(*words):
    print(*words, flush=True)


def check(what, good, seen=""):
    say("  ok   " if good else "  FAIL ", what, f"({seen})" if seen != "" else "")
    if not good:
        problems.append(what)


def run(*cmd, ok=(0,), **more):
    r = subprocess.run(cmd, text=True, capture_output=True, **more)
    if r.returncode not in ok:
        raise SystemExit(f"{' '.join(cmd)}: {r.returncode}\n{r.stdout}{r.stderr}")
    return r


class Disk:
    def __init__(self, path):
        self.path = path

    @classmethod
    def of_image(cls, gz, path):
        with open(path, "wb") as f:
            f.truncate((2048 + SYSTEM_SECTORS + 2048) * SECTOR)
        run("sfdisk", "-q", path, input=f"label: gpt\nstart=2048, size={SYSTEM_SECTORS}, name=system\n")
        unpack = subprocess.Popen(["gzip", "-dc", gz], stdout=subprocess.PIPE)
        run("dd", f"of={path}", "bs=1M", "seek=1", "conv=notrunc,sparse", "iflag=fullblock", "status=none", stdin=unpack.stdout)
        if unpack.wait():
            raise SystemExit(f"{gz}: gzip says {unpack.returncode}")
        return cls(path)

    def copy(self, path):
        run("cp", "--sparse=always", self.path, path)
        return Disk(path)

    def debugfs(self, command, at=ROOT):
        return run("debugfs", "-w", "-R", command, f"{self.path}?offset={at}").stdout

    def fsck(self, *options):
        return run("e2fsck", *options, f"{self.path}?offset={ROOT}", ok=range(256)).returncode

    def wipe_directory(self, name):
        """Its only block becomes zeros, and the file system says that it has errors."""
        block = int(self.debugfs(f"blocks {name}").split()[0])
        with open(self.path, "r+b") as f:
            f.seek(ROOT + block * 4096)
            f.write(bytes(4096))
        self.debugfs("ssv state 2")


class Machine:
    def __init__(self, disk, args, initramfs, append, name):
        self.log, self.sock = os.path.join(args.work, name + ".console"), os.path.join(args.work, name + ".sock")
        kvm = args.kvm
        if not kvm:                         # everything is slower, the limits of systemd too
            append += " systemd.default_timeout_start_sec=600 systemd.default_device_timeout_sec=600"
        # cortex-a53: the processor of the device, and without the pointer authentication that is slow to emulate
        self.p = subprocess.Popen(
            ["qemu-system-aarch64", "-M", "virt" + (",gic-version=host" if kvm else ""),
             "-accel", "kvm" if kvm else "tcg,thread=multi", "-cpu", "host" if kvm else "cortex-a53", "-smp", "4", "-m", "2048",
             "-global", "virtio-mmio.force-legacy=false", "-kernel", args.kernel, "-initrd", initramfs,
             "-append", append + " console=ttyAMA0 ignore_loglevel loglevel=7 systemd.debug_shell=hvc1",
             "-drive", f"file={disk.path},if=none,id=d0,format=raw,cache=unsafe", "-device", "virtio-blk-device,drive=d0",
             "-device", "virtio-keyboard-device", "-device", "virtio-serial-device",
             "-chardev", "null,id=c0", "-device", "virtconsole,chardev=c0",
             "-chardev", f"socket,id=c1,path={self.sock},server=on,wait=off", "-device", "virtconsole,chardev=c1",
             "-netdev", "user,id=n0,ipv6=off", "-device", "virtio-net-device,netdev=n0",
             "-nodefaults", "-display", "none", "-no-reboot", "-serial", f"file:{self.log}"], stdin=subprocess.DEVNULL)
        self.start, self.limit, self.buf, self.n = time.time(), args.limit, b"", 0
        self.s = None

    def console(self):
        with open(self.log, errors="replace") as f:
            return f.read().replace("\r", "")

    def give_up(self, why):
        self.kill()
        raise SystemExit(f"{why} after {time.time() - self.start:.0f} s; the end of the console:\n{self.console()[-6000:]}")

    def read(self, seconds):
        self.s.settimeout(seconds)
        try:
            data = self.s.recv(65536)
        except TimeoutError:
            return
        if not data:                        # the machine is gone: do not spin
            time.sleep(seconds)
        self.buf += data

    def shell(self):
        """Waits for the root shell and quiets it."""
        while self.s is None:
            s = socket.socket(socket.AF_UNIX)
            try:
                s.connect(self.sock)
                self.s = s
            except OSError:
                s.close()
                if self.p.poll() is not None:
                    raise SystemExit(f"qemu ended by itself: {self.p.returncode}") from None
                time.sleep(0.2)
        while b"READY2" not in self.buf:
            if self.p.poll() is not None:
                self.give_up("the machine went off")
            if time.time() - self.start > self.limit:
                self.give_up("no shell")
            self.s.sendall(b"\necho READY$((1+1))\n")
            for _ in range(4):
                self.read(0.5)
        self.s.sendall(b"exec sh\n")
        self.read(2)
        self.s.sendall(b"stty -echo -onlcr cols 250; export PAGER=cat SYSTEMD_PAGER= SYSTEMD_COLORS=0 TERM=dumb PS1= PS2=\n")
        self.read(2)
        self.do("true")

    def do(self, command, limit=None):
        """Runs it in the shell; its output. self.status is its exit code."""
        self.n += 1
        self.buf, mark = b"", f"END{self.n}"
        # its input is not the console: a package's script would eat the line that says it has ended
        self.s.sendall(f'{{ {command}\n}} < /dev/null\nr=$?; echo; echo {mark}""X $r\n'.encode())
        end = time.time() + (limit or self.limit)
        while time.time() < end and self.p.poll() is None:
            self.read(0.5)
            if m := re.search(f"{mark}X (\\d+)".encode(), self.buf):
                self.status = int(m[1])
                return self.buf[:m.start()].decode(errors="replace").replace("\r", "").strip()
        self.give_up(f"no answer to: {command[:80]}")

    def settled(self):
        """The end of the start: running, or degraded when a service has failed."""
        state = self.do("while s=$(systemctl is-system-running); [ \"$s\" = starting -o \"$s\" = initializing ]; do sleep 1; done; echo $s")
        say(f"  {state} after {time.time() - self.start:.0f} s here, {self.do('cut -d. -f1 /proc/uptime')} s of its own clock")
        times = [float(t) for t in re.findall(r"^\[ *([0-9.]+)\].*(?:PMOS STAGE 2|Switching root)", self.console(), re.M)]
        if len(times) > 1 and times[-1] - times[0] > STALL:
            say(f"  NOTE  {times[-1] - times[0]:.0f} s in the initramfs: probably the known stall (docs/releasing.md)")
        failed = set(self.do("systemctl --failed --no-legend --plain | awk '{print $1}'").split())
        check("no service has failed but the sound", failed <= MAY_FAIL, " ".join(sorted(failed)))
        if failed - MAY_FAIL:
            say(self.do(f"journalctl -b --no-pager -n 40 {' '.join('-u ' + u for u in sorted(failed - MAY_FAIL))}"))

    def off(self):
        self.s.sendall(b"systemctl poweroff\n")
        try:
            self.p.wait(self.limit)
        except subprocess.TimeoutExpired:
            self.give_up("poweroff did not end")
        self.s.close()

    def kill(self):
        if self.p.poll() is None:
            self.p.send_signal(signal.SIGKILL)
            self.p.wait()


def identity(m):
    return m.do("cat /etc/machine-id; hostname; cat /etc/ssh/ssh_host_*_key.pub | sha256sum; ls /etc/ssh/ssh_host_*_key | wc -l").split("\n")


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("image", help="thinksmart-debian-generic-<date>.img.gz")
    ap.add_argument("--kernel", required=True, help="the kernel made by qemu-kernel.sh")
    ap.add_argument("--commit", help="the commit that /etc/thinksmart-version must name")
    ap.add_argument("--work", help="an empty directory for the disks and the consoles, kept (default: one that is not)")
    ap.add_argument("--limit", type=int, help="seconds that a start or a command may take (default: 300 with KVM, 1500 without)")
    ap.add_argument("--no-kvm", dest="kvm", action="store_false", default=os.access("/dev/kvm", os.R_OK | os.W_OK)
                    and os.uname().machine == "aarch64", help="emulate, also where KVM is there")
    args = ap.parse_args()
    args.limit = args.limit or (300 if args.kvm else 1500)
    if args.work:
        os.makedirs(args.work, exist_ok=True)
    else:
        args.work = tempfile.mkdtemp(prefix="boot-qemu.")
        import atexit
        atexit.register(shutil.rmtree, args.work, ignore_errors=True)
    say(f"QEMU with {'KVM' if args.kvm else 'an emulated processor'}, up to {args.limit} s for each step")

    disk = Disk.of_image(args.image, os.path.join(args.work, "disk"))
    initramfs, conf = os.path.join(args.work, "initramfs"), os.path.join(args.work, "extlinux.conf")
    disk.debugfs(f"dump /initramfs {initramfs}", BOOT)
    disk.debugfs(f"dump /extlinux/extlinux.conf {conf}", BOOT)
    with open(conf) as f:
        append = re.search(r"^\s*append (.*)$", f.read(), re.M)[1]
    damaged = disk.copy(os.path.join(args.work, "damaged"))

    def machine(d, name):
        m = Machine(d, args, initramfs, append, name)
        m.shell()
        return m

    say("== first start")
    m = machine(disk, "first")
    m.settled()
    version = m.do("cat /etc/thinksmart-version")
    say("  | " + version.replace("\n", "\n  | "))
    if args.commit:
        check("the image names the commit", re.search(rf"^repository: {re.escape(args.commit)}$", version, re.M) is not None, args.commit)
    check("/boot and / are the image's", m.do("findmnt -no SOURCE /; findmnt -no SOURCE /boot").split() == ["/dev/loop0p2", "/dev/loop0p1"])
    first = identity(m)
    check("machine-id, name and three ssh host keys are made", bool(re.fullmatch(r"[0-9a-f]{32}", first[0]))
          and bool(re.fullmatch(r"thinksmart-[0-9a-f]{6}", first[1])) and first[3] == "3", f"{len(first[0])}, {first[3]}")
    check("the Wi-Fi setup is open", m.do("systemctl is-active thinksmart-setup.service") == "active")
    m.do(f"timedatectl set-ntp false; date -s @{int(time.time())}")            # this kernel has no clock
    out = m.do("for i in $(seq 120); do ip -color=never route | grep -q ^default && break; sleep 1; done; apt-get update -q 2>&1 && DEBIAN_FRONTEND=noninteractive apt-get install -y -q --no-install-recommends cron 2>&1")
    check("apt installs a package with a service", m.status == 0)
    if m.status:
        say(out[-3000:])
    m.off()
    check("the file system is clean after poweroff", disk.fsck("-fn") == 0)

    say("== second start")
    m = machine(disk, "second")
    m.settled()
    check("the same machine-id, name and keys", identity(m) == first)
    check("the installed service runs", m.do("systemctl is-enabled cron; systemctl is-active cron").split() == ["enabled", "active"])
    m.off()

    say("== start with a directory of the root file system wiped")
    damaged.wipe_directory("/usr/share/doc/thinksmart")
    probe = damaged.copy(os.path.join(args.work, "probe"))
    check("e2fsck -p does not dare to repair it", probe.fsck("-p") & 4 != 0)
    os.unlink(probe.path)
    m = machine(damaged, "damaged")
    m.settled()
    check("the journal says that it was repaired", "the root file system was damaged" in m.do("journalctl -b -t thinksmart -o cat"))
    m.off()
    check("the file system is clean after it", damaged.fsck("-fn") == 0)

    say("BOOT OK" if not problems else f"BOOT FAILED: {len(problems)} checks")
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
