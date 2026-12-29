#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 Andrea Mattera
"""Debian on a Lenovo ThinkSmart View (CD-18781Y) in one go: the system image over EDL.

The device is in EDL mode (unplug the power, hold Vol+ and Vol-, plug it in, release after 5-10 s) and connected
with a USB-A to USB-C cable. What is on it does not matter: Lenovo's Android, or an earlier install.

    install.py [--app ID ...]       downloads the image, lk2nd and the boot picture of the latest release
    install.py --release v0.6       the same from that release (a candidate has to be named)
    install.py --image IMAGE.img.gz --lk2nd lk2nd.img [--splash PICTURE.splash]     your own files, no download
    install.py --dry-run ...        reads the partition table and prints every step, writes nothing
    install.py --restore DIR        writes a backup made by this script back (the whole eMMC)

The script says first what is needed (the device, its power supply, a USB-A to USB-C cable; it checks the disk
space and `edl`, which it can install itself) and waits for Enter. Then four steps, each saying what comes next:
the download, connecting the device (the buttons to press, then it waits until the device shows up), the backup
of the whole eMMC (8 GB, resumable, the only way back to Lenovo's firmware) and the install (lk2nd, the partition
table, the image, the boot picture). Whatever is written is read back. Anything that is not this
device is refused. The device then opens its setup: join "thinksmart-setup-..." with a phone or a computer and
give it the network and a login (docs/wifi-setup.md).

A backup folder is for one device. The first copy in it stays: it is the one that brings Lenovo's firmware back. A
second device is told by the serial number of its eMMC (a digest of it is kept next to the copy) and sent to a folder
of its own, before anything is written to it.

--app ID (may be repeated) has that application's box ticked in the setup, e.g. --app home-companion: the image
is the same, the script writes the choice into it before sending it (the list a device offers is
/etc/thinksmart-setup/apps.d of the image). The image has some ticked by itself (home-companion, from v0.6).

What is downloaded is checked against the release's SHA256SUMS before anything is written, and kept in the backup
folder: a second run does not download it again.

Needs Python 3.10+ and bkerler/edl (https://github.com/bkerler/edl) as `edl` in PATH, or --edl. Every step by hand,
and what to do when something stops half way: docs/flashing.md.
"""
import argparse
import base64
import contextlib
import gzip
import hashlib
import os
import re
import shlex
import shutil
import struct
import subprocess
import sys
import tempfile
import threading
import time
import urllib.error
import urllib.request
import zlib

SECTOR = 512
TOTAL = 15269888                 # sectors of the eMMC of every unit seen (7,818,182,656 bytes)
SYSTEM_START = 923648
SYSTEM_SECTORS = 14280671        # after repartitioning; the image must fit
STOCK_SYSTEM_SECTORS = 3145728
PART = 1048576                   # backup in parts of 512 MiB: a part that fails is read again, the others stay
LOOK = 2048                      # what is read again of a large file, in each place: 1 MiB
SMALL = 65536                    # up to 32 MiB (the size of `persist`) a file is read back whole
PROOF = 4096                     # how much of `persist` tells whose a copy is: 2 MiB, with the times of its files
SPLASH_OFFSET = 8                # sectors: the picture starts 4096 bytes into the splash partition
FIXED = 23                       # partitions 1-23 (modem ... boot, recovery, devinfo) are never moved
WHOSE = "emmc.bin.device"        # next to a copy: which device it is of, as a digest of a serial number

# The partition table after repartitioning, as it is on every device installed so far: `system` grown to the end,
# a new `persist` in the last 32 MiB. Byte for byte the table published by rickx/ubuntu-thinksmart
# (partitions/gpt_ubuntu_main.bin and the entries + header of gpt_ubuntu_backup.bin); zlib + base85.
GPT_MAIN_SHA = "c62e6b310ff0550a7adff647babdcad69ecb264095d4af67f1061c10023d8682"
GPT_BACKUP_SHA = "686f76bd992aa954a039877a637912defc29d96f0669b3463c0821e02579d49b"
GPT_MAIN = (
    "c-rlk3rrJt7{LFPs^w{MV|N6kO%ZH(Y(in^wqmIuD8z0&hH>h^%0sq-qfD*SDAUOv*${#8R6AS%8<;XmSz%)oosR$$7L~^U9SC*0p|T=4#qN"
    "M3qZOBocFC4~zsu!%y~i)#|GxkC-"
    "5~`0mzjeGwOTEO_@&j}_}f=U$O2ZaX1?qf8jcVJZ6N+RbviD4{0N0SW9qIfa=(Y%_q3zu_SOysOA}oyxyXV!hdk~@tow+SUaDck)A{#PByG9"
    "XujKfr)yFHUo%7Ds_*~kgbbX;HedK~>-"
    "_4O_;~6%Q2gj(>FQbc4654`dkjOy)GiJ)j3#=FW(l=VA#wWx#X18W!uuojQt>_b0)KR;BL}(tG%*S~;*To_+5*i_XzWSisrj%~Mx9y6OGGSW"
    "s^~2vq?QLPWHy$n9X|{2X361n(dVVpnY%zl0tw!3@-8eT$eqY0OviHq>Dx1y1-BpLq$IiKNhf&YPr~FiX|7P?i@-"
    "X`IcPL0Of7D!_vrsZ{Y;D$(ew_4Tw3+>zQ8aqP0DtDl$EFM0xPC|0e$ZyUgT)TCk=3fJo>dGDr>=J9)JEc@7qigyC!=i!=iW^5-"
    "#@bM(QZpqm*NKg;Daxh?ZinhMxV)VX!Ho}m4!*a;@Jn+(4LDgd+T$JTXjh4IgzqCR=_My39+T&q!(lA`cu%Ze`Nl<v+g>Lc(838sJ*Wih97X"
    "iNiVkaalhfw6Z1cK<2|mI(^}cXx;#Zhg6Qp-P(hmDwZ`FxU$efTmJQ;h7xUEhkJp~<L<NXNaYpr1s%Ty#tEe=0aq|uj4qt|oUd-"
    "#senZAVfBZT9=hHc%$78dUMNc36p7j$>dNH}aUrc16;hZe5yEVQ3hFmMZxbG(7QTU|}ww$^1ang&`>-"
    "zt!|6(E+W?zRGAF<7*`>Te#cT0S=&x`C9D^IPG3vtqmHT{*}bJqSsm6Vyl{+(Z_z8B)@T#{vF-xYwO8Uz8p_6;h_woehFO`Nxa+)njBf8>us"
    "jWGVbqv^uw@mHU%yPQSsVF)&jc3HQZyYi;|7P|iN{ugHi|LFwZr8XzSLyi`7ls@=HL&+Ep^*)|sr6}GJW;$|5RL3K|uj~26#Mm37{~p|H&3y"
    "0Y$d$@LpI}vc&>p)k&5A(HuiG;>RJwb&$~zD;n|%L>G}G%p+lc-XO>E;0@;8qy;9X;>1M?m4CUz`yd|xK0X}Tu4z~H$mn$oqA`3PA|`sZ8d#"
    "2-z}`XpjWF>?LAtzidB`>(XnQ^yWx*Detv8tGr~B)?%*SbzLY0<h0kR)_j8&ylaUez;~oqEGoPb^OMO9--"
    "@(l8>y*>*SX?*Oi<wr+P({9m{zq>P&B#Pd?jmc>ODgZb|yBbo|K^`Iki0;25G8OJ?mKP^a2i4j1^9EO!|k?c{jBo1J0n_s!*_7hT4FFv&fnM"
    ")XOq7Sr`l*8i<2k>~(P2E=cDsx7B8+&if9OvbJ&YHrGJRTc8mTZ@>Kfkg)xo~`!~Zbg1~srBZcWTNuL809VK|I114*#-"
    "L#BnN&X;cjgY+;hF}CDrH<U$rJP->2e3v{-VL9QPi*uj_3Sc_$_^Kx~9r000000000000000000000000000000000000000000000001-"
    "d2TOwly8"
)
GPT_BACKUP = (
    "c-mXE;KJ*tJB?l14`giHt~T@dF7qpKJGHGA^?yJ4rQy|g3kC)z1`zl^pM?Pl2;?&4Go&!2GUPH)2E@2_hM!cje%v3+*O-x&aeC^-i4!$e-"
    "haRCaq`A}EO%}*FtCBuF+yn=NMk5wNM@iMI6ZIEi7UD5zyHRz<!h4Li=Iq6noxg1Uib98H5FX3wagq)d&SZ0F9yOCD%h{HYr(y{r&&F={QRP"
    "!Dq}Z8c&dhygzmu!C(@W+e2_n2D*>~g1>OE6h8zY%itS&77XNayv$+4AT{~T<^4Wa9De6xpp!SM$V7EVsA(0`Q0{bU_@8uM_ZtFPLuk*TKxs"
    "ryv=&Ie%x9V;C^tI7b&3JdX1k_$}9#s2_7z!v(d)WN{b8f`H8eUGVWrv*J{oZ6zApx~lTmYN>l=_~5p?+2Hf*lSr-"
    "n%&TGu9L?`J%Jkr}231&a-L$3d>4-BsnCY_KGW@+F!y@#lS!V|LZD!RQ+zKAu7l6C~Qthi<|`1UU36V`ziN5F#mhUezP@E^;`94-^^{HS-"
    "GXDLH_Oj(Wk%u*`u_MWz9PYsJ-GwsP==(o-$wwkj9WsRr?vYa+rK~W8u&(K3i^R?6gV(YOlBnZu=<-"
    "2lVhaetM$cIB0R&l%0!2+RiCGlz`eRz6IU>VqglS9IRiv?=^Dy>+@jk`G!{v4vbDK<Rpz**(IR%iXT9=A5s1n1JeTe<&b>01{bpZTfg3|skH"
    "lVmMg8YbA#KKWC^If;%D&LZ$!5Ja}F+0$kO=bH0Sv@A0xHpQ}|@=xH2Rh@^`h9IdqWs`ZNXx4zN0VC=ILsTo_y!f~XMwkACzgBl~~*v3*yku"
    "-udPkNa^)@CLWG1I&INRQo~oUpf`+Kb&P}Ai6%pXWs0aD}KNE!Z`73km=&-"
    "eA||l2XlV^kh{+TYHvK6{l&nrr$+tTRxhZ~`ZC;k=R0%ngEu^CrSE*PcmMLXY;w$IUDJzOZZa@%LE0bTTxj)A0kHl_1kxE4*?;ygzrzEi=kB"
    "wVKjz)EQ0`dezw69{%9HXA+S|_b{|}$Vz`z5spPdKA|B1j{pAUp3R4#wtf6;JX@buaRfyTd+rtVfxX5fI@&yUM~%1UAM@Mm@vU+BC&$i;H{m"
    "MFnLUd;>wF#CB??5B?J85o{iDViHG^On;ZwSCK1a<iC(u9-"
    "i*I^oEpVDniT%3q@b83cHt_Vc0GUj$Bn`M@$b6<8Nnl5PL9=Z(_5UuQcmx72#~<Cd{$)6|KQj(e}pJFoTk67!4+&lv<D_Wl<~wI5RcXENjgY"
    "k+(T{4coS`t(~NrXHJ*Osu;0+_vQN){R?Myp~m9d?wo>Z*=h+g9OChd;g!K<-baB$(Kr%R?x@=>urzmH@6hI_f^_v-"
    "f*vd^4R9!k55hqy(Z5x-`K^VQh6U5?)Uz`K+#tKPItw?6i`fsTrdho!6+C7qhJ(_f>AIEM!_f;1+)jQZk`GOjzJ-"
    "y8I~9z|4??)KX88++TUS>s#Ai}uzrw{w7`r<yFYm^$kX0z%fO@X2`X*^#0{Vh>WVKKqoF(a0RS9||IP"
)


# /etc/thinksmart-setup/ticked of the image: this line, then room for application ids up to TICKED_SIZE bytes, all
# line feeds when nothing is ticked. The setup reads it; --app fills it in the image file, where it is found by
# this line (file data of ext4 is neither compressed nor checksummed, and the file fits in one block).
TICKED_MAGIC = b"#@thinksmart-setup-ticked-applications@#\n"
TICKED_SIZE = 256


REPO = "m0s4ik/thinksmart-view-debian"
# What a release carries for this script: (what, pattern of the file's name, needed).
RELEASE_FILES = (("image", r"thinksmart-debian-generic-.*\.img\.gz", True),
                 ("lk2nd", r"lk2nd-.*\.img", True),
                 ("splash", r".*\.splash", False))


class Stop(Exception):
    """Something is not as expected: said in one line, nothing more is done."""


def blob(text, sha):
    data = zlib.decompress(base64.b85decode(text))
    if hashlib.sha256(data).hexdigest() != sha:
        raise Stop("this script is damaged (partition table checksum)")
    return data


def parse_gpt(primary):
    """34 sectors from LBA 0 -> (total sectors, {number: (name, start, sectors)})."""
    h = primary[SECTOR:2 * SECTOR]
    if h[:8] != b"EFI PART":
        raise Stop("no GPT on the device: not a ThinkSmart View, or the eMMC is empty")
    other = struct.unpack_from("<Q", h, 32)[0]
    entries_lba, count, size = struct.unpack_from("<QII", h, 72)
    parts = {}
    for i in range(count):
        e = primary[entries_lba * SECTOR + i * size:entries_lba * SECTOR + (i + 1) * size]
        if len(e) < size or e[:16] == bytes(16):
            continue
        first, last = struct.unpack_from("<QQ", e, 32)
        name = e[56:128].decode("utf-16-le").split("\0")[0]
        parts[i + 1] = (name, first, last - first + 1)
    return other + 1, parts


def classify(primary):
    """'installed' (our table already), 'stock' (Lenovo's table), or Stop."""
    ours = blob(GPT_MAIN, GPT_MAIN_SHA)
    total, parts = parse_gpt(primary)
    if total != TOTAL:
        raise Stop(f"the eMMC has {total} sectors, not {TOTAL}: an unknown variant, nothing written")
    _, want = parse_gpt(ours)
    for n in range(1, FIXED + 1):
        if parts.get(n) != want[n]:
            raise Stop(f"partition {n} is {parts.get(n)}, expected {want[n]}: not the layout of a ThinkSmart View")
    if primary[:len(ours)] == ours:
        return "installed", parts
    system = parts.get(24)
    if system and system[0] == "system" and system[1] == SYSTEM_START:
        return ("stock" if system[2] == STOCK_SYSTEM_SECTORS else "other"), parts
    raise Stop("no `system` partition where it should be: an unknown layout, nothing written")


def by_name(parts, name):
    for p in parts.values():
        if p[0] == name:
            return p
    raise Stop(f"no `{name}` partition")


def sha256(path, label=None):
    """The checksum of a file; with a label its bar is shown, for the files that take a while."""
    h, size, done = hashlib.sha256(), os.path.getsize(path), 0
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 24), b""):
            h.update(chunk)
            done += len(chunk)
            if label:
                status(label, done * 100 // size)
    return h.hexdigest()


TTY = sys.stdout.isatty()
COLOR = TTY and not os.environ.get("NO_COLOR") and os.environ.get("TERM") != "dumb"
UTF = "utf" in (getattr(sys.stdout, "encoding", "") or "").lower()
STEPS = 4
EDL_VENV = "edl-venv"
# The commit that was used on a device. Without it pip takes the newest one, which may not start, or write differently.
EDL_SOURCE = "git+https://github.com/bkerler/edl@1cda1a616748d608667b2d13b73a28d3197ceb45"
EDL_PACKAGES = "sudo apt install git gcc python3-dev python3-venv libusb-1.0-0"
_live = False


def paint(text, *codes):
    """Colour for a terminal that shows it; plain text otherwise (a pipe, NO_COLOR)."""
    return f"\033[{';'.join(codes)}m{text}\033[0m" if COLOR and codes else text


BOLD, DIM, ACCENT, GREEN, AMBER, RED = "1", "2", "38;5;161", "38;5;77", "38;5;215", "38;5;203"
MARK = {"ok": ("\u2713" if UTF else "ok", GREEN), "do": ("\u203a" if UTF else ">", ACCENT),
        "warn": ("!", AMBER), "stop": ("\u2717" if UTF else "x", RED)}

# The device seen from the front: the speaker on the left, the screen, the camera in its corner.
DEVICE = ("\u256d\u2500\u2500\u2500\u2500\u2500\u2500\u252c" + "\u2500" * 27 + "\u256e",
          "\u2502 \u2591\u2591\u2591\u2591 \u2502" + " " * 24 + "\u25cf  \u2502",
          "\u2502 \u2591\u2591\u2591\u2591 \u2502" + " " * 27 + "\u2502",
          "\u2502 \u2591\u2591\u2591\u2591 \u2502{title}\u2502",
          "\u2502 \u2591\u2591\u2591\u2591 \u2502{sub}\u2502",
          "\u2502 \u2591\u2591\u2591\u2591 \u2502" + " " * 27 + "\u2502",
          "\u2570\u2500\u2500\u2500\u2500\u2500\u2500\u2534" + "\u2500" * 27 + "\u256f")
DEVICE_ASCII = ("+------+" + "-" * 27 + "+", "| :::: |" + " " * 24 + "o  |", "| :::: |" + " " * 27 + "|",
                "| :::: |{title}|", "| :::: |{sub}|", "| :::: |" + " " * 27 + "|", "+------+" + "-" * 27 + "+")


def say(msg=""):
    global _live
    if _live:
        sys.stdout.write("\r\033[K")
        _live = False
    print(msg, flush=True)


def note(kind, msg):
    """One line with its mark: ok (done or right), do (yours to do), warn, stop."""
    mark, colour = MARK[kind]
    say(f"  {paint(mark, colour, BOLD)} {msg}")


def bar(pct, width=24):
    full = max(0, min(width, pct * width // 100))
    if UTF:
        return paint("\u2588" * full, ACCENT) + paint("\u2591" * (width - full), DIM)
    return "[" + "#" * full + "." * (width - full) + "]"


def status(msg, pct=None):
    """One line that is rewritten in place: what is going on right now, with a bar when there is a percentage.
    Nothing when the output is not a terminal."""
    global _live
    if TTY:
        # never as wide as the window: a line that wraps is not rewritten, it piles up
        room = max(20, min(78, shutil.get_terminal_size().columns - 2))
        if pct is None:
            line = "  " + paint(msg[:room - 2], DIM)
        else:
            wide = max(6, min(24, room - 40))
            text = max(6, room - wide - 7)
            line = f"  {msg[:text]:<{text}} {bar(pct, wide)} {pct:3d}%"
        sys.stdout.write("\r\033[K" + line)
        sys.stdout.flush()
        _live = True


def left(start, pct):
    """What a bar still takes, for its label: once it has gone on long enough to tell, and only when it is minutes."""
    gone = time.monotonic() - start
    minutes = gone * (100 - pct) / max(pct, 0.1) / 60
    return f", {minutes + 0.5:.0f} min left" if gone > 20 and pct >= 1 and minutes >= 1 else ""


def banner(sub):
    rows = DEVICE if UTF else DEVICE_ASCII
    say()
    for row in rows:
        if "{title}" in row:
            left, right = row.split("{title}")
            say("   " + paint(left, DIM) + paint("ThinkSmart View".center(27), BOLD) + paint(right, DIM))
        elif "{sub}" in row:
            left, right = row.split("{sub}")
            say("   " + paint(left, DIM) + paint(sub.center(27), ACCENT) + paint(right, DIM))
        else:
            say("   " + paint(row, DIM))
    say()


def step(n, title):
    say()
    say(f"{paint(chr(0x25a0) if UTF else '#', ACCENT)} {paint(f'Step {n} of {STEPS}', DIM)}  {paint(title, BOLD)}")


def pause(args, ask, what="go on"):
    """A wizard's stop between steps: the person reads what comes next and says when. Not with --yes, and not when
    nobody is at a keyboard."""
    if getattr(args, "guided", False):
        if ask(f"  {paint(MARK['do'][0], ACCENT, BOLD)} Press {paint('Enter', BOLD)} to {what} (q stops): ").strip().lower() == "q":
            raise Stop("nothing was written")


def confirm(ask, question, no="nothing written"):
    """Only a typed yes goes on, only no or q stops; anything else (an Enter by mistake) asks again."""
    while True:
        answer = ask(f"  {paint(MARK['do'][0], ACCENT, BOLD)} {question} Type {paint('yes', BOLD)} to go on, "
                     f"{paint('no', BOLD)} to stop: ").strip().lower()
        if answer == "yes":
            return
        if answer in ("no", "n", "q", "quit"):
            raise Stop(no)
        say(paint("    Neither yes nor no: nothing has been done yet.", AMBER))


def command(*args):
    """The line that runs this script with these arguments, the way it was started (install.sh says how)."""
    start = os.environ.get("THINKSMART_COMMAND") or shlex.join((sys.executable or "python3", sys.argv[0]))
    return f"{start} {shlex.join(args)}"


def intro(disk, need, free, dry=False):
    """The first screen: what this is, what the person needs, what this computer has."""
    say(f"  This puts Debian on a Lenovo ThinkSmart View, in {STEPS} steps: download, connect the device, backup, install.")
    say("  About 30 minutes, most of it waiting." + paint("  Ctrl-C stops at any time; nothing is lost.", DIM))
    if dry:
        note("ok", "--dry-run: everything is checked and read, nothing is written")
    say()
    say(paint("  You need", BOLD))
    note("do", "the ThinkSmart View and its power supply, within reach of this computer")
    note("do", f"a USB-A to USB-C cable {paint('(C-to-C often is not seen)', DIM)}")
    if need and free < need:
        note("stop", f"{disk} {paint(f'(only {free} GB free)', DIM)}")
    else:
        note("ok", disk + (" " + paint(f"({free} GB free)", DIM) if need else ""))


def explain(text):
    say(paint("  " + text, DIM))


def enter_edl():
    """The three things to do at the device, as a list one cannot misread."""
    b = paint
    return "\n".join((
        f"    {b('1', ACCENT, BOLD)}  {b('Unplug', BOLD)} the power supply of the ThinkSmart View.",
        f"    {b('2', ACCENT, BOLD)}  {b('Connect', BOLD)} its USB-C port to this computer",
        f"       {b('with a USB-A to USB-C cable: C-to-C often is not seen.', DIM)}",
        f"    {b('3', ACCENT, BOLD)}  {b('Hold both volume buttons', BOLD)}, plug the power supply in,",
        f"       keep holding {b('10 seconds', BOLD)}, release.",
        f"       {b('The screen stays black: that is right.', DIM)}"))


def usb_seen():
    """Is a device in EDL mode (05c6:9008) on USB? True, False, or None when this system cannot be asked."""
    try:
        if sys.platform.startswith("linux"):
            base = "/sys/bus/usb/devices"
            for d in os.listdir(base):
                try:
                    with open(f"{base}/{d}/idVendor") as v, open(f"{base}/{d}/idProduct") as pr:
                        if v.read().strip() == "05c6" and pr.read().strip() == "9008":
                            return True
                except OSError:
                    pass
            return False
        if sys.platform == "darwin":
            out = subprocess.run(["ioreg", "-p", "IOUSB", "-l"], capture_output=True, text=True, timeout=10).stdout
            return "QUSB__BULK" in out or bool(re.search(r'"idVendor" = 1478\b[\s\S]{0,400}?"idProduct" = 36872\b', out)
                                               or re.search(r'"idProduct" = 36872\b[\s\S]{0,400}?"idVendor" = 1478\b', out))
    except (OSError, subprocess.SubprocessError):
        pass
    return None


def find_edl(given):
    """The edl command as a list, or None: --edl, `edl` in PATH, or the one this script installed next to itself.
    What is wrong with it is said here, in its own words: later it would look like a device that does not answer."""
    folders = (EDL_VENV, os.path.join(os.path.dirname(os.path.abspath(__file__)), EDL_VENV))
    ours = [[os.path.join(folder, sub)] for folder in folders for sub in ("bin/edl", "Scripts/edl.exe")]
    for cmd in [given.split()] if given else [["edl"], *ours]:
        if not shutil.which(cmd[0]):
            continue
        status("Looking whether edl starts ...")
        try:
            r = subprocess.run([*cmd, "--help"], capture_output=True, text=True, errors="replace", timeout=120)
        except (OSError, subprocess.SubprocessError) as e:
            wrong = str(e)
        else:
            said = (r.stdout + r.stderr).strip().splitlines() or [f"it ends with {r.returncode}"]
            wrong = r.returncode and said[-1]
        if not wrong:
            if no_libusb():
                note("warn", "libusb was not found on this computer: edl starts without it, and then sees no device.")
                say("      " + ("brew install libusb" if sys.platform == "darwin" else "sudo apt install libusb-1.0-0"))
            return cmd
        note("warn", f"`{' '.join(cmd)}` does not start: {wrong}")
    return None


def no_libusb():
    from ctypes.util import find_library
    return not (find_library("usb-1.0") or os.path.exists("/opt/homebrew/lib/libusb-1.0.dylib"))


def linux_missing():
    """Of the packages edl is installed with, those that are not here."""
    import importlib.util
    import sysconfig
    here = {"git": shutil.which("git"), "gcc": shutil.which("gcc"),
            "python3-dev": os.path.exists(os.path.join(sysconfig.get_paths()["include"], "Python.h")),
            "python3-venv": importlib.util.find_spec("ensurepip"), "libusb-1.0-0": not no_libusb()}
    return [package for package, there in here.items() if not there]


# How far an installation is when pip says this: it gives no percentage. Measured, 37 s in all.
PIP_SAYS = ((r"Cloning ", 3), (r"Resolved .* to commit", 14), (r"Installing build dependencies: started", 30),
            (r"Preparing metadata .*done", 38), (r"Building wheel for .*started", 42),
            (r"Successfully built", 78), (r"Installing collected packages", 80), (r"Successfully installed", 100))


def with_bar(label, line):
    """Run a command that installs something, with a bar: it follows what pip says, and between two of those moments
    goes on by itself, slower and slower, never past the next one. -> (exit code, what it said)"""
    status(label, 0)
    p = subprocess.Popen(line, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL, text=True,
                         errors="replace", env={**os.environ, "PYTHONUNBUFFERED": "1", "PIP_NO_INPUT": "1",
                                                "PIP_DISABLE_PIP_VERSION_CHECK": "1"})
    said, at = [], {"pct": 0, "since": time.monotonic()}

    def reader():
        for text in p.stdout:
            said.append(text)
            for pattern, pct in PIP_SAYS:
                if pct > at["pct"] and re.search(pattern, text):
                    at.update(pct=pct, since=time.monotonic())

    t = threading.Thread(target=reader, daemon=True)
    t.start()
    try:
        while t.is_alive():
            t.join(0.3)
            pct, gone = at["pct"], time.monotonic() - at["since"]
            upto = next((x for _, x in PIP_SAYS if x > pct), 100)
            status(label, int(pct + (upto - pct) * 0.95 * gone / (gone + 8)))
        code = p.wait()
    except BaseException:                            # Ctrl-C: nothing goes on behind the person's back
        p.kill()
        raise
    if not code:
        status(label, 100)
    return code, "".join(said)


def get_edl(given, ask):
    """find_edl, and when there is none that works: say what it is and offer to install it into ./edl-venv."""
    cmd = find_edl(given)
    if cmd:
        return cmd
    if given:
        raise Stop(f"`{given}` (--edl) is not a program that works on this computer")
    note("do", "edl, the program that talks to the device: not on this computer yet")
    mac, linux = sys.platform == "darwin", sys.platform.startswith("linux")
    brew = mac and no_libusb()
    if brew and not shutil.which("brew"):
        note("warn", "It needs libusb, which on macOS comes with Homebrew (https://brew.sh): install Homebrew first.")
        brew = False
    missing = linux and linux_missing()
    if missing:
        note("warn", "It needs these packages first (on Debian and Ubuntu, in another terminal):")
        say("      sudo apt install " + " ".join(missing))
    programs = os.path.join(EDL_VENV, "Scripts" if os.name == "nt" else "bin")
    jobs = ([("libusb", ["brew", "install", "libusb"])] if brew else []) + [
        ("edl", [sys.executable, "-m", "venv", "--clear", EDL_VENV]),
        ("edl", [os.path.join(programs, "pip"), "install", EDL_SOURCE])]
    say(paint(f"    It goes into the folder ./{EDL_VENV}{', and libusb is installed with Homebrew' if brew else ''}. "
              "About a minute.", DIM))
    if ask(f"  {paint(MARK['do'][0], ACCENT, BOLD)} Press {paint('Enter', BOLD)} to install it (n = no): "
           ).strip().lower() in ("n", "no", "q"):
        raise Stop("edl is needed. To install it by hand:\n      " + "\n      ".join(" ".join(line) for _, line in jobs)
                   + "\n    then run this script again")
    for what, line in jobs:
        try:
            code, said = with_bar(f"Installing {what}", line)
        except OSError as e:
            raise Stop(f"`{line[0]}` could not be run ({e}): install edl by hand, then run this script again") from None
        if code:
            say(said.strip()[-600:])
            needs = ". What it needs on Debian and Ubuntu: " + EDL_PACKAGES if linux else ""
            raise Stop(f"`{' '.join(line)}` failed (above). Fix that, then run this script again" + needs)
    cmd = find_edl(os.path.join(programs, "edl"))
    if not cmd:
        raise Stop("edl was installed but does not work here: install it by hand, then run this again with --edl PATH")
    note("ok", "edl installed")
    return cmd


WHAT = {"image": "the system", "lk2nd": "the bootloader", "splash": "the boot picture"}


def http_json(url):
    import json
    req = urllib.request.Request(url, headers={"User-Agent": "thinksmart-install", "Accept": "application/vnd.github+json"})
    with urllib.request.urlopen(req, timeout=60) as r:
        return json.load(r)


def http_download(url, path, what=None):
    """To path, through path.part; an interrupted download starts again."""
    req = urllib.request.Request(url, headers={"User-Agent": "thinksmart-install"})
    with urllib.request.urlopen(req, timeout=60) as r, open(path + ".part", "wb") as f:
        total, done = int(r.headers.get("Content-Length") or 0), 0
        for chunk in iter(lambda: r.read(1 << 20), b""):
            f.write(chunk)
            done += len(chunk)
            if total >> 20:
                status(f"Downloading {what or os.path.basename(path)}, {done >> 20} of {total >> 20} MB",
                       done * 100 // total)
            else:
                status(f"Downloading {what or os.path.basename(path)} ...")
    os.replace(path + ".part", path)


def fetch_release(tag, folder, want=("image", "lk2nd", "splash"), repo=REPO):
    """The files of a release into folder, each checked against the release's SHA256SUMS. -> {what: path}

    tag None: the latest release (candidates are never "latest": name them)."""
    api = f"https://api.github.com/repos/{repo}/releases/" + (f"tags/{tag}" if tag else "latest")
    try:
        rel = http_json(api)
    except urllib.error.HTTPError as e:
        raise Stop(f"release {tag or 'latest'} of {repo}: not found ({e.code})") from None
    except OSError as e:
        raise Stop(f"cannot reach GitHub ({e}): download the files by hand and give --image and --lk2nd") from None
    name = rel.get("tag_name", tag or "latest")
    assets = {a["name"]: a["browser_download_url"] for a in rel.get("assets", [])}
    picked = {}
    for what, pattern, needed in RELEASE_FILES:
        if what not in want:
            continue
        names = sorted(n for n in assets if re.fullmatch(pattern, n))
        if len(names) > 1:
            raise Stop(f"release {name} has more than one {what} ({', '.join(names)}): give it with --{what}")
        if names:
            picked[what] = names[0]
        elif needed:
            raise Stop(f"release {name} of {repo} has no {what} to download"
                       + (" (images come with releases from v0.6: name one with --release)" if not tag else ""))
    if not picked:
        return {}
    if "SHA256SUMS" not in assets:
        raise Stop(f"release {name} has no SHA256SUMS: nothing downloaded")
    os.makedirs(folder, exist_ok=True)
    sums_path = os.path.join(folder, f"SHA256SUMS-{name}")
    try:
        http_download(assets["SHA256SUMS"], sums_path)
        with open(sums_path) as f:
            sums = {parts[1].lstrip("*"): parts[0] for parts in (line.split() for line in f) if len(parts) == 2}
        out = {}
        for what, fname in picked.items():
            if fname not in sums:
                raise Stop(f"{fname} is not in the SHA256SUMS of release {name}: not used")
            path = os.path.join(folder, fname)
            if not (os.path.exists(path) and sha256(path) == sums[fname]):
                http_download(assets[fname], path, WHAT[what])
                if sha256(path) != sums[fname]:
                    os.remove(path)
                    raise Stop(f"{fname} does not match the checksum of release {name}: removed, nothing written")
                note("ok", f"{WHAT[what][0].upper()}{WHAT[what][1:]}: {paint('downloaded, checksum right', DIM)}")
            else:
                note("ok", f"{WHAT[what][0].upper()}{WHAT[what][1:]}: {paint('already here, checksum right', DIM)}")
            out[what] = path
    except OSError as e:
        raise Stop(f"download failed ({e}); run the script again") from None
    return out


def spots(path, places):
    """Where a file is compared with the device, as (first sector, sectors): the whole of it when it is small, otherwise
    its beginning, its end and places between them, each where the file is not empty if there is such a place."""
    size = -(-os.path.getsize(path) // SECTOR)
    if size <= SMALL:
        return [(0, size)]
    out = []
    with open(path, "rb") as f:
        for i in range(places):
            stretch = range(size * i // places, size * (i + 1) // places, LOOK)
            for at in stretch if i < places - 1 else reversed(stretch):
                f.seek(at * SECTOR)
                if f.read(LOOK * SECTOR).strip(b"\0"):
                    break
            out.append((at, min(LOOK, size - at)))
    return out


class Edl:
    """bkerler/edl, one command at a time. It reconnects to the device at every call."""

    total, part = TOTAL, PART                         # what is copied, and in what pieces (sectors)

    def __init__(self, cmd, dry=False, ask=input):
        self.cmd, self.dry, self.ask = cmd, dry, ask
        self.last = self.error = ""                   # the end of the last command's output; what edl failed with
        self.device = None                            # which device this is: a digest of its eMMC's serial number
        self.asked = False                            # edl said that number, or was asked for it, since EDL mode

    def run(self, *args, grows=None, expect=0, label=None, timeout=1800, quiet=90, span=(0, 1), since=None):
        """Run one command; True if it worked. Its output is read (and its percentage shown under `label`);
        `grows` is a file being read, `expect` its final size. No sign of life for a while ends it:
        `quiet` seconds without output, or 90 s for a file that does not grow whatever edl says.
        `span`: which stretch of the bar this command is, when it is one of several, and `since` when they began."""
        p = subprocess.Popen([*self.cmd, *map(str, args)], stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        seen = {"at": time.monotonic(), "pct": None, "tail": b""}

        def reader():                                 # edl prints a progress bar: unread, the pipe fills and it hangs
            for chunk in iter(lambda: p.stdout.read1(4096), b""):
                if chunk.strip(b". \r\n"):            # a dot a second is edl waiting for a device that is not there
                    seen["at"] = time.monotonic()
                seen["tail"] = (seen["tail"] + chunk)[-20000:]
                m = re.findall(rb"(\d{1,3})(?:\.\d+)?\s?%", chunk)
                if m:
                    seen["pct"] = min(100, int(m[-1]))

        t = threading.Thread(target=reader, daemon=True)
        t.start()
        start = moved = time.monotonic()
        size = -1
        killed = False
        while not killed:
            t.join(0.5)                               # its output ends when edl does
            if not t.is_alive():
                break
            now = time.monotonic()
            pct = seen["pct"]
            if grows:
                sz = os.path.getsize(grows) if os.path.exists(grows) else 0
                if sz != size:
                    size, moved = sz, now
                if expect:
                    pct = sz * 100 // expect
            if label:
                if pct is not None:
                    pct = 100 * span[0] + min(100, pct) * (span[1] - span[0])
                    # what a run that goes on from an earlier one did not read now says nothing about its speed
                    status(label + (left(start, pct) if span == (0, 1) else since(pct) if since else ""), int(pct))
                else:
                    status(f"{label} ... {int(now - start)} s")
            if now - start > timeout or now - max(moved, seen["at"]) > quiet or (grows and now - moved > 90):
                p.kill()                 # edl does not always exit by itself when the connection drops
                killed = True
        p.wait()
        t.join(2)
        self.last = seen["tail"].decode("utf-8", "replace")
        self.error = self.why() if p.returncode and not killed else ""
        self.same_device()
        return p.returncode == 0

    def why(self):
        """The last thing edl said, for the person: not its dots, not its bar, never a serial number."""
        lines = [re.sub(r"\033\[[0-9;]*m", "", x).strip() for x in re.split(r"[\r\n]+", self.last)]
        return ([x for x in lines if x.strip(". ") and "%" not in x and "serial" not in x.lower()] or [""])[-1][:200]

    def same_device(self):
        """edl says the serial number of the eMMC in the first command after EDL mode. Its digest is kept; when another
        one comes, another device was connected in the place of the first, and nothing more is done."""
        m = re.search(r"serial_num\W+([1-9]\d*)", self.last.replace("&quot;", '"'))
        if m:
            device = hashlib.sha256(f"ThinkSmart View, eMMC {m[1]}".encode()).hexdigest()
            if self.device not in (None, device):
                raise Stop("this is another ThinkSmart View than the one this began with: nothing was written to it. "
                           "Connect the first one and run this again")
            self.device, self.asked = device, True

    def ask_number(self):
        """For when edl had been used since EDL mode, and did not say the number by itself. Once: a device that does not
        answer this is not asked again before every write."""
        if not self.asked:
            self.asked = True
            self.run("send", 'getstorageinfo physical_partition_number="0"', timeout=60)

    def there(self, what):
        """One sector is read: is the device there? And it is seen whether it is still the same one."""
        with tempfile.TemporaryDirectory() as d:
            path = os.path.join(d, "sector")
            ok = self.run("rs", 0, 1, path, grows=path, expect=SECTOR, label=what)
            if ok and os.path.exists(path) and os.path.getsize(path) == SECTOR:
                self.ask_number()
                return True
        return False

    def retry(self, what, *args, check=lambda: True, **kw):
        """Until it works: the device leaves EDL after a few idle minutes, and USB connections drop."""
        look = args[0] == "ws"
        while True:
            if (not look or self.there(what)) and self.run(*args, label=what, **kw) and check():
                return
            say()
            note("warn", f"{what} stopped: the connection to the device dropped.")
            if self.error:
                say(f"    edl ended with: {self.error}")
            say("    Nothing is lost, what is done stays done. Put the device in EDL mode again:\n" + enter_edl())
            if self.ask(f"  {paint(MARK['do'][0], ACCENT, BOLD)} Enter when that is done (q = stop here): ").strip().lower() == "q":
                raise Stop("stopped; run the script again to go on from here")
            look, self.asked = True, False

    def read(self, start, count, path, what, places=0, **kw):
        """Sectors of the device into a file. With `places`, that many of them are read again and have to be the same:
        a read that went wrong can have the right length."""
        tmp = path + ".part"

        def whole():
            return os.path.exists(tmp) and os.path.getsize(tmp) == count * SECTOR

        for _ in range(2):
            if os.path.exists(tmp):
                os.remove(tmp)
            self.retry(what, "rs", start, count, tmp, check=whole, grows=tmp, expect=count * SECTOR,
                       timeout=600 + (count * SECTOR >> 20), **kw)
            if not places or self.holds(start, tmp, places, what, **kw):
                os.replace(tmp, path)
                return
            note("warn", f"{what}: read again, it is not the same.")
        raise Stop(f"{what} reads differently every time: nothing was written to the device. "
                   "Try another cable or another USB port, then run this again")

    def sectors(self, start, count, what, **kw):
        """Sectors of the device, as bytes."""
        with tempfile.TemporaryDirectory() as d:
            path = os.path.join(d, "sectors")
            self.read(start, count, path, what, **kw)
            with open(path, "rb") as f:
                return f.read()

    def holds(self, start, path, places, what, span=None, since=None):
        """Is this file on the device, from this sector on? Its spots are read and compared.
        With a `span`, the bar stays at its end: this is the last bit of it."""
        looks = spots(path, places)
        with open(path, "rb") as f:
            for n, (at, count) in enumerate(looks):
                here = (span[1], span[1]) if span else (n / len(looks), (n + 1) / len(looks))
                f.seek(at * SECTOR)
                want = f.read(count * SECTOR)
                if self.sectors(start + at, count, what, span=here, since=since)[:len(want)] != want:
                    return False
        return True

    def write(self, start, path, what):
        """A file onto the device, from this sector on, and read back: edl ends well also when the device refused it."""
        size = os.path.getsize(path)
        if self.dry:
            say(f"  {paint('would write', DIM)} {what} {paint(f'({size} bytes at sector {start})', DIM)}")
            return
        for _ in range(2):
            self.retry(f"Writing {what}", "ws", start, path, timeout=600 + (size >> 20), quiet=180)
            if self.holds(start, path, 6, f"Checking {what}"):
                note("ok", what[0].upper() + what[1:] + " written" + (f" ({size >> 20} MB)" if size >> 20 else ""))
                return
            note("warn", f"{what}: written, but the device does not hold it.")
        raise Stop(f"the device did not take {what}, twice: this is NOT finished, and the device may not start as it "
                   "is. Put it in EDL mode again and run this again, with another cable or USB port if you can")

    def reset(self):
        if not self.dry:
            self.run("reset", timeout=30)        # may print USBError(5); the device restarts anyway

    def find_device(self, path, wait=time.sleep):
        """Wait for the device in EDL mode and read its partition table into path. Says what to do, then what it
        sees, and after a while what usually is wrong. Ends only with the table read, or Ctrl-C."""
        say("  Put the device in EDL mode:\n" + enter_edl())
        say()
        say(paint("  Waiting for the device. Nothing to type: this goes on by itself (Ctrl-C stops).", DIM))
        tmp, start, tries, hinted = path + ".part", time.monotonic(), 0, False
        while True:
            seen = usb_seen()
            waited = int(time.monotonic() - start)
            if seen is False:
                status(f"not on USB yet ... {waited} s")
                if waited >= 45 and not hinted:
                    hinted = True
                    note("warn", "Still not seen. What usually helps:")
                    say("      - a USB-A to USB-C cable, or a hub with a USB-A port (not C-to-C)\n"
                        "      - holding BOTH volume buttons before the power goes in, and 10 full seconds after\n"
                        "      - another USB port (USB 2.0 is the safest)\n"
                        "    Unplug the power and do the three steps again; this keeps looking.")
                wait(1)
                continue
            status("device on USB, reading its partition table ..." if seen else f"looking for the device ... {waited} s")
            if os.path.exists(tmp):
                os.remove(tmp)
            self.device, self.asked = None, False
            ok = self.run("rs", 0, 34, tmp, grows=tmp, timeout=60 if seen else 25)
            if ok and os.path.exists(tmp) and os.path.getsize(tmp) == 34 * SECTOR:
                self.ask_number()
                os.replace(tmp, path)
                note("ok", "Device found")
                return
            tries += 1
            if tries == 2 and self.error:
                note("warn", f"edl ended with: {self.error}")
            if seen and tries == 2:
                note("warn", "The device is on USB but does not answer. Usually:")
                say(("      - no access to USB: run this script with sudo, or install edl's udev rules\n"
                     "      - ModemManager took it: sudo systemctl stop ModemManager\n"
                     if sys.platform.startswith("linux") else "")
                    + "      - it sat in EDL too long: unplug the power and do the three steps again")
            if seen is None and waited >= 45 and not hinted:
                hinted = True
                note("warn", "Still not found. Use a USB-A to USB-C cable (not C-to-C), hold BOTH volume buttons")
                say("    before the power goes in and 10 full seconds after, try another USB port. This keeps looking.")
            wait(1)


class DemoEdl(Edl):
    """--demo: no device and no edl. Every command takes a few seconds and moves its bar; a read gives a made-up
    device with Lenovo's partition table, a write goes nowhere."""

    total, part = 15 * 8, 8

    def __init__(self, ask=input):
        super().__init__(["edl"], ask=ask)

    def holds(self, *args, **kw):
        return True

    def run(self, *args, grows=None, expect=0, label=None, span=(0, 1), **kw):
        cmd = args[0]
        if expect == SECTOR:                          # the look at the device before a write
            label = None
        seconds = {"reset": 0.3}.get(cmd, 1.2 if cmd == "rs" else 4.0 if "system" in (label or "") else 1.0)
        t0 = time.monotonic()
        while label and time.monotonic() - t0 < seconds:
            status(label, int(100 * (span[0] + min(1, (time.monotonic() - t0) / seconds) * (span[1] - span[0]))))
            time.sleep(0.05)
        if cmd == "rs":
            start, count, out = int(args[1]), int(args[2]), args[3]
            # Lenovo's table: `system` short, the old persist elsewhere (here inside the few sectors that are "copied")
            table = bytearray(blob(GPT_MAIN, GPT_MAIN_SHA))
            struct.pack_into("<Q", table, 2 * SECTOR + 23 * 128 + 40, SYSTEM_START + STOCK_SYSTEM_SECTORS - 1)
            struct.pack_into("<QQ", table, 2 * SECTOR + 26 * 128 + 32, 104, 111)
            with open(out, "wb") as f:
                f.write(table[start * SECTOR:(start + count) * SECTOR].ljust(count * SECTOR, b"\0"))
        return True


def demo_files(folder):
    """Stand-ins for the release's files, 'downloaded' with their bar."""
    made = {"image": ("thinksmart-debian-generic-demo.img", b"\0" * 510 + b"\x55\xaa" + TICKED_MAGIC
                      + b"\n" * (TICKED_SIZE - len(TICKED_MAGIC)), 369),
            "lk2nd": ("lk2nd-demo.img", b"ANDROID!" + bytes(64), 1),
            "splash": ("demo.splash", b"SPLASH!!" + bytes(64), 1)}
    out = {}
    for what, (name, data, megabytes) in made.items():
        out[what] = os.path.join(folder, name)
        with open(out[what], "wb") as f:
            f.write(data)
        steps = 40 if megabytes > 10 else 6
        for i in range(steps + 1):
            if megabytes > 1:
                status(f"Downloading {WHAT[what]}, {megabytes * i // steps} of {megabytes} MB", i * 100 // steps)
            else:
                status(f"Downloading {WHAT[what]} ...")
            time.sleep(0.06)
        note("ok", f"{WHAT[what][0].upper()}{WHAT[what][1:]}: {paint('downloaded, checksum right', DIM)}")
    return out


def on_disk(f):
    """The file really on the disk, not only in memory: what follows destroys the other copy of it."""
    f.flush()
    os.fsync(f.fileno())


def put(path, data):
    """A small file, whole or not there."""
    with open(path + ".tmp", "wb") as f:
        f.write(data)
        on_disk(f)
    os.replace(path + ".tmp", path)


def copy_files(folder):
    """What there is of a copy in this folder: all of it, or as far as it got (and the parts of an unfinished one)."""
    names = sorted(os.listdir(folder)) if os.path.isdir(folder) else []
    return [os.path.join(folder, n) for n in names if re.fullmatch(r"emmc\.bin(\.tmp)?|part-\d{8}\.bin", n)]


def made(folder):
    """The day of that copy."""
    return time.strftime("%d %B %Y", time.localtime(max(map(os.path.getmtime, copy_files(folder))))).lstrip("0")


def complete(folder, total):
    """The whole copy in this folder, or None."""
    out = os.path.join(folder, "emmc.bin")
    whole = os.path.exists(out + ".sha256") and os.path.exists(out) and os.path.getsize(out) == total * SECTOR
    return out if whole else None


def room(folder, total, part):
    """Bytes a copy in this folder still takes: what was read already counts, one part is there twice for a while."""
    if complete(folder, total):
        return 0
    have = sum(os.path.getsize(f) for f in copy_files(folder) if not f.endswith("emmc.bin"))
    return max(0, total * SECTOR - have) + part * SECTOR


def in_copy(folder, start, count, part):
    """These sectors out of the copy in this folder, b"" when they are not in it."""
    first = start // part * part
    for name, begins in (("emmc.bin", 0), ("emmc.bin.tmp", 0), (f"part-{first:08d}.bin", first)):
        path = os.path.join(folder, name)
        if os.path.exists(path):
            with open(path, "rb") as f:
                f.seek((start - begins) * SECTOR)
                data = f.read(count * SECTOR)
            if len(data) == count * SECTOR:
                return data
    return b""


def backup(edl, folder):
    """The whole eMMC into folder/emmc.bin, with its checksum. It is read in parts, and each one is on the disk before
    the next is read: a copy that was interrupted goes on from there."""
    out = os.path.join(folder, "emmc.bin")
    tmp = out + ".tmp"
    whose = os.path.join(folder, WHOSE)
    if edl.device:
        put(whose, (edl.device + "\n").encode())
    elif os.path.exists(whose) and not copy_files(folder):
        os.remove(whose)                             # it was of a copy that is not here any more
    if complete(folder, edl.total):
        return out
    if os.path.exists(out):                          # not whole, but it may be all that is left of what a device had
        n = next(n for n in range(1, 1000) if not os.path.exists(f"{out}.{n}"))
        os.rename(out, f"{out}.{n}")
        note("warn", f"{out} was never finished: it is kept as emmc.bin.{n}, and the device is copied again")
    need, free = room(folder, edl.total, edl.part), shutil.disk_usage(folder).free
    if free < need:
        raise Stop(f"the backup needs {-(-need >> 30)} GB more in {folder}, {free >> 30} GB are free")
    starts = range(0, edl.total, edl.part)
    have = os.path.getsize(tmp) // SECTOR if os.path.exists(tmp) else 0
    began, first = time.monotonic(), None

    def since(pct):                                  # the time that is left, from what this run has read
        return left(began, (pct - first) * 100 / (100 - first)) if first < 100 and pct > first else ""

    with open(tmp, "r+b" if have else "wb") as o:
        for start in starts:
            count = min(edl.part, edl.total - start)
            path = os.path.join(folder, f"part-{start:08d}.bin")
            if have >= start + count and not os.path.exists(path):
                continue                             # it is in there already, and was on the disk before its file went
            if not (os.path.exists(path) and os.path.getsize(path) == count * SECTOR):
                first = start * 100 / edl.total if first is None else first
                edl.read(start, count, path, "Backup", places=2, since=since,
                         span=(start / edl.total, (start + count) / edl.total))
            o.seek(start * SECTOR)
            o.truncate()
            with open(path, "rb") as f:
                shutil.copyfileobj(f, o, 1 << 20)
            on_disk(o)
            os.remove(path)
            have = start + count
    put(out + ".sha256", f"{sha256(tmp, 'Checksum of the backup')}  emmc.bin\n".encode())
    os.replace(tmp, out)
    with contextlib.suppress(OSError):               # the new name too, on a disk that can do that
        fd = os.open(folder, os.O_RDONLY)
        os.fsync(fd)
        os.close(fd)
    note("ok", f"Backup complete: {out}")
    say(paint("    Keep it: it is the only way back to what was on the device.", DIM))
    return out


def intact(full):
    """Is a copy still what was read from the device?"""
    with open(full + ".sha256") as f:
        return f.read().split()[:1] == [sha256(full, "Checking the backup")]


def belongs(edl, folder, table):
    """Is the copy in this folder of the device that is connected? None when nothing tells.

    The serial number of the eMMC does. Without it (the copy is from before it was kept, or edl does not say it)
    `persist` can, on a device that still has the table of its copy: Android writes the time of every start in it, so
    the same `persist` is the same device. A different one says nothing: Android may have run since the copy. Nor does
    the one on an installed device: v0.6-rc1 gave a second device the `persist` of the first."""
    whose = os.path.join(folder, WHOSE)
    if edl.device and os.path.exists(whose):
        with open(whose) as f:
            return f.read().strip() == edl.device
    if table != blob(GPT_MAIN, GPT_MAIN_SHA) and in_copy(folder, 0, 34, edl.part) == table:
        for name, start, _ in parse_gpt(table)[1].values():
            here = in_copy(folder, start, PROOF, edl.part) if name == "persist" else b""
            # the superblock of an ext4 that was mounted at least once
            if here[1080:1082] == b"\x53\xef" and here[1068:1072] != bytes(4):
                return edl.sectors(start, PROOF, "Whose copy is it") == here or None
    return None


def own_copy(edl, folder, table, args, ask, other):
    """Stop, unless the copy in this folder is of the device that is connected: with the copy of another one, what this
    one has would be lost, or replaced by what the other one had. When nothing tells, the person is asked."""
    copy = f"the copy in {folder}, of {made(folder)},"
    mine = belongs(edl, folder, table)
    if mine is False:
        raise Stop(f"{copy} is of another ThinkSmart View. Nothing was written. {other}")
    if mine:
        note("ok", f"{copy[0].upper()}{copy[1:]} is of this device")
        return
    note("warn", f"Nothing tells whether {copy} is of this device.")
    say("    It is, if no other ThinkSmart View was ever connected with this folder in use.")
    if args.yes:
        raise Stop(f"a person has to answer this: run it again without --yes. Nothing was written. {other}")
    if not args.dry_run:
        confirm(ask, "Is it of this device?", f"nothing was written. {other}")


def unpacked(path, folder):
    """An .img as it is. An .img.gz as an .img next to the backup, new every time: a newer image can have the same name.
    """
    if not path.endswith(".gz"):
        return path
    out = os.path.join(folder, os.path.basename(path)[:-3])
    if os.path.exists(out):
        os.remove(out)
    size, whole = os.path.getsize(path), SYSTEM_SECTORS * SECTOR
    with open(path, "rb") as packed, gzip.open(packed) as src, open(out + ".tmp", "wb") as dst:
        for chunk in iter(lambda: src.read(1 << 20), b""):           # empty stretches stay holes: ~1 GB on disk
            # half of the bar for what is read, half for what is written: the end of the image is empty, and takes no reading
            status("Unpacking the image", int(50 * packed.tell() / size + min(50, 50 * dst.tell() / whole)))
            if chunk.count(0) == len(chunk):
                dst.seek(len(chunk), 1)
            else:
                dst.write(chunk)
        dst.truncate()
    os.replace(out + ".tmp", out)
    note("ok", "The image is unpacked")
    return out


def tick_apps(image, apps):
    """Write the ticked applications into the image file (none: untick). -> how many copies of the list were set."""
    for a in apps:
        if not re.fullmatch(r"[a-z0-9][a-z0-9._-]{0,63}", a):
            raise Stop(f"--app {a}: not an application id (lower-case letters, digits, . _ -)")
    room = TICKED_SIZE - len(TICKED_MAGIC)
    body = "".join(a + "\n" for a in apps).encode()
    if len(body) > room:
        raise Stop("--app: too many applications for the room in the image")
    body += b"\n" * (room - len(body))
    found, step, keep, size = [], 1 << 24, len(TICKED_MAGIC) - 1, os.path.getsize(image)
    with open(image, "r+b") as f:
        pos, tail = 0, b""
        while True:
            chunk = f.read(step)
            if not chunk:
                break
            buf = tail + chunk
            i = buf.find(TICKED_MAGIC)
            while i >= 0:
                found.append(pos - len(tail) + i)
                i = buf.find(TICKED_MAGIC, i + 1)
            tail, pos = buf[-keep:], pos + len(chunk)
            status("Preparing the image", pos * 100 // size)
        done = 0
        for at in found:
            f.seek(at + len(TICKED_MAGIC))
            old = f.read(room)
            # only a list: line feeds and ids (a copy of the marker elsewhere, e.g. in a document, is left alone)
            if len(old) == room and re.fullmatch(rb"(?:[a-z0-9][a-z0-9._-]*\n)*\n*", old):
                if old != body:
                    f.seek(at + len(TICKED_MAGIC))
                    f.write(body)
                done += 1
    if apps and not done:
        raise Stop(f"{image} has no list of ticked applications (an image before v0.6?): --app cannot be used with it")
    return done


def check_files(image, lk2nd, splash, boot_sectors, splash_sectors):
    with open(image, "rb") as f:
        mbr = f.read(SECTOR)
    if mbr[510:] != b"\x55\xaa":
        raise Stop(f"{image} is not a disk image (no partition table inside)")
    if os.path.getsize(image) > SYSTEM_SECTORS * SECTOR:
        raise Stop(f"{image} is larger than the system partition")
    with open(lk2nd, "rb") as f:
        if f.read(8) != b"ANDROID!":
            raise Stop(f"{lk2nd} is not a boot image (lk2nd)")
    if os.path.getsize(lk2nd) > boot_sectors * SECTOR:
        raise Stop(f"{lk2nd} is larger than the boot partition")
    if splash:
        with open(splash, "rb") as f:
            if f.read(8) != b"SPLASH!!":
                raise Stop(f"{splash} is not a boot picture (image/tools/make-splash.py makes one)")
        if os.path.getsize(splash) > (splash_sectors - SPLASH_OFFSET) * SECTOR:
            raise Stop(f"{splash} is larger than the splash partition")


def install(args, edl, ask=input):
    step(2, "Connect the device")
    explain("The device has to be started in a service mode (EDL) so that this computer can read and write it.")
    explain("Have the USB cable and the device's power supply at hand.")
    pause(args, ask, "see how")
    gpt_path = os.path.join(args.backup_dir, "gpt-now.bin")
    edl.find_device(gpt_path)
    with open(gpt_path, "rb") as f:
        primary = f.read()
    state, parts = classify(primary)
    note("ok", {"installed": "It already runs this system: a new install over the old one",
                "stock": "It runs Lenovo's Android",
                "other": "It runs another system on the ThinkSmart View's layout"}[state])
    boot, splash_part = by_name(parts, "boot"), by_name(parts, "splash")
    image = args.image
    if not (args.dry_run and image.endswith(".gz")):
        check_files(image, args.lk2nd, args.splash, boot[2], splash_part[2])
        if not args.dry_run:
            # always set, also to "none": an image file used before with --app does not keep that choice
            tick_apps(image, args.app)

    full, begun = None, [] if args.skip_backup else copy_files(args.backup_dir)
    if begun:
        folder = os.path.normpath(args.backup_dir)
        folder = next(f for f in (f"{folder}-{n}" for n in range(2, 1000))       # or the one it has already
                      if not os.path.exists(f) or belongs(edl, f, primary))
        again = [a for i, a in enumerate(args.given) if "--backup-dir" not in (a.split("=")[0], args.given[i - 1])]
        other = "A folder of its own for this device:\n      " + command(*again, "--backup-dir", folder)
        own_copy(edl, args.backup_dir, primary, args, ask, other)
        full = complete(args.backup_dir, edl.total)
        if in_copy(args.backup_dir, 0, 34, edl.part) not in (b"", primary) and (state == "stock" or not full):
            raise Stop(f"the copy in {args.backup_dir} is of another system than the one the device has now, and does "
                       f"not bring Lenovo's Android back. Nothing was written. {other}")
        if full and state != "installed" and not args.dry_run and not intact(full):
            raise Stop(f"{full} does not match its checksum: it could not bring the device back. Nothing was written. "
                       "Move it away and run this again, the device is then copied anew")
    before = os.path.join(args.backup_dir, "gpt-before.bin")
    if not args.dry_run and not os.path.exists(before):
        put(before, primary)

    say()
    say(paint("  What happens next", BOLD))
    if args.skip_backup:
        note("warn", "NO backup (--skip-backup): what is on the device cannot be brought back")
    elif full:
        say(f"    1. no new copy: the one in {paint(args.backup_dir, BOLD)}, of {made(args.backup_dir)}, is kept")
        say(paint("       It brings back what the device had then. What it has now is not copied.", DIM))
    else:
        say(f"    1. the whole device is copied to {paint(args.backup_dir, BOLD)}  {paint('about 20 minutes', DIM)}")
        if any(not f.endswith("emmc.bin") for f in begun):
            say("       going on from the parts that are there")
    say(f"    2. the new system is written  {paint('about 5 minutes', DIM)}"
        + (f"\n       {paint(', '.join(args.app), BOLD)} ticked in its setup" if args.app else ""))
    say("    3. the device restarts and shows a QR code for its setup")
    say(paint("  Leave the cable and the power alone until this says Done.", AMBER))
    if args.dry_run:
        say()
        note("ok", "--dry-run: nothing is copied or written; the writes are only listed")
    elif not args.yes:
        say()
        confirm(ask, "Everything on the device is replaced.")

    step(3, "Backup")
    if args.dry_run:
        say(paint("  skipped in a dry run", DIM))
    elif args.skip_backup:
        note("warn", "skipped (--skip-backup)")
    else:
        if full:
            note("ok", f"The copy of {made(args.backup_dir)} is kept: {full}")
        else:
            explain("Everything on the device is copied to this computer first: the only way back to what it has now.")
        full = backup(edl, args.backup_dir)

    step(4, "Install")
    explain("The device is written now: the bootloader, the partition table, the system, the boot picture.")
    explain("Each is read back and compared.")
    main, tail = blob(GPT_MAIN, GPT_MAIN_SHA), blob(GPT_BACKUP, GPT_BACKUP_SHA)
    first, second, persist = (os.path.join(args.backup_dir, name)
                              for name in ("gpt-main.bin", "gpt-backup.bin", "persist-original.bin"))
    put(first, main)
    put(second, tail)
    old = []
    if full and state != "installed":
        # the old persist (calibration files of Android) lies inside the new `system`: carried over from the copy, where
        # it is where the table of the copy says
        old = [p for p in parse_gpt(in_copy(args.backup_dir, 0, 34, edl.part))[1].values() if p[0] == "persist"]
        for _, start, count in old:
            put(persist, in_copy(args.backup_dir, start, count, edl.part))
    edl.write(boot[1], args.lk2nd, "the bootloader (lk2nd)")
    # The first table comes last: with it the device counts as installed, and a run that goes on from here leaves the
    # tables and persist alone.
    if old:
        edl.write(by_name(parse_gpt(main)[1], "persist")[1], persist, "the original persist")
    at = TOTAL - len(tail) // SECTOR
    if state != "installed" or not edl.holds(at, second, 1, "Checking the partition table"):
        edl.write(at, second, "the partition table (second copy)")
    if state != "installed":
        edl.write(0, first, "the partition table")
    edl.write(SYSTEM_START, image, "the system")
    if args.splash:
        edl.write(splash_part[1] + SPLASH_OFFSET, args.splash, "the boot picture")
    edl.reset()
    if args.dry_run:
        say()
        note("ok", "--dry-run: nothing was written. Run it again without --dry-run to install.")
        return
    banner("Debian is installed")
    say(paint("  Done.", GREEN, BOLD) + " The device restarts by itself.")
    say(paint("  If its screen stays black for a minute, unplug the power and plug it in again.", DIM))
    say()
    say(paint("  Now, at the device", BOLD))
    say(f"    {paint('1', ACCENT, BOLD)}  Its screen shows a QR code: scan it with a phone,")
    say(f"       or join the Wi-Fi {paint('thinksmart-setup-...', BOLD)} from a computer and open {paint('http://10.42.0.1/', BOLD)}")
    say(f"    {paint('2', ACCENT, BOLD)}  Type the code shown on the screen and follow the page: Wi-Fi, login, applications"
        + (f"\n       {paint('(' + ', '.join(args.app) + ' is already ticked)', DIM)}" if args.app else ""))
    if full:
        say()
        say(f"  Your backup, of {made(args.backup_dir)}: {paint(full, BOLD)}")
        say(paint("  Keep it. To go back to what was there then:", DIM))
        say(paint(f"    {command('--restore', args.backup_dir)}", DIM))


def restore(args, edl, ask=input):
    full = complete(args.restore, edl.total)
    if not full:
        raise Stop(f"{args.restore} has no complete backup: it takes the whole emmc.bin and its emmc.bin.sha256")
    if not intact(full):
        raise Stop(f"{full} does not match its checksum: not written")
    note("ok", "The backup is whole")
    gpt_path = os.path.join(args.restore, "gpt-now.bin")
    edl.find_device(gpt_path)
    with open(gpt_path, "rb") as f:
        own_copy(edl, args.restore, f.read(), args, ask, "A copy goes back only to the device it was made from")
    if not args.yes and not args.dry_run:
        confirm(ask, "The whole device is replaced by the backup.")
    edl.write(0, full, "the backup")
    edl.reset()
    say()
    note("ok", "--dry-run: nothing was written." if args.dry_run else
         "Done. The device restarts with what the backup holds.")


def main(argv=None, ask=input):
    ap = argparse.ArgumentParser(prog="install", description=__doc__.split("\n")[0])
    ap.add_argument("--image", help="the system image (.img or .img.gz); without it: downloaded from the release")
    ap.add_argument("--lk2nd", help="lk2nd for this device; without it: downloaded from the release")
    ap.add_argument("--splash", help="boot picture to put in place of the Lenovo logo; without it: the release's")
    ap.add_argument("--no-splash", action="store_true", help="leave the boot picture on the device as it is")
    ap.add_argument("--release", metavar="TAG", help="the release to download from (default: the latest; "
                    "a candidate must be named), e.g. v0.6")
    ap.add_argument("--app", action="append", default=[], metavar="ID",
                    help="tick this application in the device's setup (may be repeated), e.g. home-companion")
    ap.add_argument("--backup-dir", default="thinksmart-backup", help="where the backup of the device goes")
    ap.add_argument("--skip-backup", action="store_true", help="do not copy the eMMC first (no way back)")
    ap.add_argument("--restore", metavar="DIR", help="write the backup in DIR back to the device")
    ap.add_argument("--edl", help="the edl command (default: `edl` in PATH, or the one this script installed)")
    ap.add_argument("--dry-run", action="store_true", help="read the partition table, print the steps, write nothing")
    ap.add_argument("--yes", action="store_true", help="do not ask before writing")
    ap.add_argument("--demo", action="store_true", help="show every step with a made-up device: nothing is "
                    "downloaded, read or written, no device and no edl are needed")
    args = ap.parse_args(argv)
    args.given = sys.argv[1:] if argv is None else list(argv)
    if sys.version_info < (3, 10):
        ap.error(f"Python 3.10 or newer is needed, edl does not install on this one ({sys.version.split()[0]})")
    if args.no_splash and args.splash:
        ap.error("--splash and --no-splash together")
    for f in (args.image, args.lk2nd, args.splash):
        if f and not os.path.isfile(f):
            ap.error(f"{f}: no such file")
    args.guided = sys.stdin.isatty() and not args.yes
    try:
        if args.demo:
            return demo(args, ask)
        if args.restore:
            banner("back to a backup")
            say("  The whole device is rewritten from " + paint(args.restore, BOLD))
            edl = Edl(get_edl(args.edl, ask), dry=args.dry_run, ask=ask)
            restore(args, edl, ask)
            return 0
        banner("Debian  ·  install" if UTF else "Debian - install")
        os.makedirs(args.backup_dir, exist_ok=True)
        copy = 0 if args.skip_backup or args.dry_run else room(args.backup_dir, Edl.total, Edl.part)
        # 3 GB for the image, packed and unpacked; what is there of it already does not have to fit again
        there = sum(f.stat().st_blocks * 512 for f in os.scandir(args.backup_dir) if re.search(r"\.img(\.gz)?$", f.name))
        need, free = max(0, (3 << 30) - there) + copy, shutil.disk_usage(args.backup_dir).free
        short, need, free = free < need, -(-need >> 30), free >> 30
        intro(f"{need} GB of disk in {os.path.abspath(args.backup_dir)}", need, free, dry=args.dry_run)
        if short:
            raise Stop(f"{need} GB are needed in {os.path.abspath(args.backup_dir)}, {free} GB are free: "
                       "make room, or give another folder with --backup-dir")
        had = find_edl(args.edl)
        edl = Edl(had or get_edl(args.edl, ask), dry=args.dry_run, ask=ask)
        if had:                                      # one that was installed just now is said already
            note("ok", "edl, the program that talks to the device"
                 + ("" if edl.cmd == ["edl"] else " " + paint("(" + " ".join(edl.cmd) + ")", DIM)))
        say()
        explain("Nothing is written to the device before you type yes.")
        pause(args, ask, "start")

        step(1, "Download")
        explain("The system image, the bootloader and the boot picture come from the release on GitHub (about 390 MB),")
        explain(f"into {os.path.abspath(args.backup_dir)}. Each is checked against the release's checksums.")
        want = [w for w in ("image", "lk2nd") if not getattr(args, w)]
        if not (args.splash or args.no_splash) and (want or args.release):
            want.append("splash")
        if want or args.release:
            if args.image and args.lk2nd and not want:
                note("ok", "your own files: nothing to download")
            for what, path in fetch_release(args.release, args.backup_dir, want).items():
                setattr(args, what, path)
        else:
            note("ok", "your own files: nothing to download")
        if not args.dry_run:                         # now: later the device would wait for it, and leave EDL mode
            try:
                args.image = unpacked(args.image, args.backup_dir)
            except (EOFError, zlib.error) as e:
                raise Stop(f"{args.image} is cut short or damaged ({e}): get it again") from None
        install(args, edl, ask)
    except Stop as e:
        say()
        note("stop", "Stopped: " + str(e).replace(": ", ":\n    ", 1) if len(str(e)) > 70 else f"Stopped: {e}")
        return 1
    except (KeyboardInterrupt, EOFError):
        say()
        note("warn", "Interrupted. Nothing is lost: run it again to go on from here.")
        return 130
    except OSError as e:                             # the disk is full, or a folder that cannot be written
        say()
        note("stop", f"Stopped: {e}")
        return 1
    return 0


def demo(args, ask=input):
    """The whole install as a person sees it, on a made-up device, in about a minute."""
    global usb_seen
    banner("Debian  \u00b7  demo" if UTF else "Debian - demo")
    note("warn", "DEMO: a made-up device. Nothing is downloaded, read or written; no cable is needed.")
    shown = os.path.abspath("thinksmart-backup")
    intro(f"11 GB of disk in {shown}", 0, 0)
    note("do", "edl, the program that talks to the device: not on this computer yet")
    say(paint(f"    It goes into the folder ./{EDL_VENV}. About a minute.", DIM))
    if not args.yes and ask(f"  {paint(MARK['do'][0], ACCENT, BOLD)} Press {paint('Enter', BOLD)} to install it "
                            "(n = no): ").strip().lower() in ("n", "no", "q"):
        raise Stop("edl is needed")
    for i in range(41):
        status("Installing edl", i * 100 // 40)
        time.sleep(0.06)
    note("ok", "edl installed")
    say()
    explain("Nothing is written to the device before you type yes.")
    args.guided = not args.yes
    pause(args, ask, "start")
    real, t0 = usb_seen, [None]

    def seen():                                       # the device "appears" 8 seconds after the wait begins
        t0[0] = t0[0] or time.monotonic()
        return time.monotonic() - t0[0] > 8

    cwd = os.getcwd()
    with tempfile.TemporaryDirectory() as folder:
        try:
            usb_seen = seen
            os.chdir(folder)                          # the made-up files live here; the names shown are the real ones
            args.backup_dir, args.dry_run, args.skip_backup = "thinksmart-backup", False, False
            os.makedirs(args.backup_dir)
            step(1, "Download")
            explain("The system image, the bootloader and the boot picture come from the release on GitHub (about 390 MB),")
            explain(f"into {shown}. Each is checked against the release's checksums.")
            for what, path in demo_files(args.backup_dir).items():
                setattr(args, what, path)
            install(args, DemoEdl(ask), ask)
        finally:
            usb_seen = real
            os.chdir(cwd)
    say()
    note("warn", "That was the demo: nothing was touched. Without --demo it is the real install.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
