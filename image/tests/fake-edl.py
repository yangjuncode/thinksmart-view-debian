#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 Andrea Mattera
"""Stand-in for bkerler/edl in the tests: the eMMC is the file named by FAKE_EMMC, and every command is added to
FAKE_EMMC.log. Knows rs, ws, send getstorageinfo and reset, and prints what the real one (1cda1a6) prints on this
device: in the first command after EDL mode (FAKE_EMMC.loader is not there) it starts the loader and says the serial
numbers, later it says neither.

FAKE_FAIL=3      the first 3 commands fail, as with a dropped connection; FAKE_FAIL="ws 0 " every one that starts so
FAKE_REFUSE=0    the device refuses a write at sector 0, and edl ends well all the same; 0:1 only the first time
FAKE_SHORT="ws 0"  only half of a write at sector 0 (or of a read, "rs 0") arrives, and edl ends well; "ws 0:1" as above
FAKE_WRONG=0     a read at sector 0 has the right length, but a late answer of the device is in it; 0:1 as above
FAKE_MUTE=1      no serial number is said, as with another version of edl
"""
import os
import sys
import zlib

S = 512
emmc = os.environ["FAKE_EMMC"]
args = sys.argv[1:]
line = " ".join(args) + " "
if args == ["--help"]:
    print("Usage: edl rs <start_sector> <sectors> <filename> ...")
    sys.exit(0)
with open(emmc + ".log", "a") as log:
    log.write(line.strip() + "\n")


def times(what):
    """How often this has happened to this eMMC already."""
    path = f"{emmc}.{what}"
    n = int(open(path).read()) if os.path.exists(path) else 0
    with open(path, "w") as f:
        f.write(str(n + 1))
    return n


def struck(name, where):
    """Is this what that variable names, and has it not happened as many times as asked yet?"""
    what, _, often = os.environ.get(name, "").partition(":")
    return what == str(where) and (not often or times(name) < int(often))


def progress(verb, done, total):
    prefix, left = ("Progress:", ", ") if done else ("Done", "")
    pct = 100 * done // total
    text = f"{prefix} |{'█' * (pct // 10):-<10}| {pct:5.1f}% {verb} (Sector 0x{done // S:X} of 0x{total // S:X}{left})"
    sys.stdout.write("\r" + (text + " 0.00 MB/s").ljust(79) + ("\n" if done == total else ""))
    sys.stdout.flush()


sys.stdout.reconfigure(encoding="utf-8")
print("Capstone library is missing (optional).\nKeystone library is missing (optional).\n"
      "Qualcomm Sahara / Firehose Client V3.62 (c) B.Kerler 2018-2025.\nmain - Trying with no loader given ...\n"
      "main - Waiting for the device")
fail = os.environ.get("FAKE_FAIL", "0")
if times("calls") < int(fail) if fail.isdigit() else line.startswith(fail):
    print("DeviceClass - USBError(5, 'Input/Output Error')")
    sys.exit(1)
number = 0 if os.environ.get("FAKE_MUTE") else zlib.crc32(emmc.encode()) | 1
print("main - Device detected :)")
if os.path.exists(emmc + ".loader"):
    print("main - Mode detected: firehose\nfirehose\nfirehose - [LIB]: \033[31mSector size in XML 4096 does not match "
          "disk sector size 512\033[0m")
else:
    open(emmc + ".loader", "w").close()
    print(f'sahara - Protocol version: 2, Version supported: 1\nmain - Mode detected: sahara\nsahara - \nVersion 0x2\n'
          f'------------------------\nCPU detected:      "APQ8053"\nSerial:            {number ^ 0xffff:#010x}\n\n'
          "sahara - Successfully uploaded programmer :)\nmain - Trying to connect to firehose loader ...")
    if number:
        print(f"firehose - Storage report:\nfirehose - total_blocks:15269888\nfirehose - serial_num:{number}\n"
              "firehose - prod_name:8GTF4R")
if args[0] == "rs":
    start, count, out = int(args[1]), int(args[2]), args[3]
    late = b'<?xml version="1.0" encoding="UTF-8" ?>\n<data>\n' if struck("FAKE_WRONG", start) else b""
    with open(emmc, "rb") as f, open(out, "wb") as o:
        f.seek(start * S)
        o.write((late + f.read(count * S))[:count * S // (2 if struck("FAKE_SHORT", f"rs {start}") else 1)])
    progress("Read", 0, count * S)
    progress("Read", count * S, count * S)
    print(f"Dumped sector {start} with sector count {count} as {out}.")
elif args[0] == "ws":
    start, src = int(args[1]), args[2]
    size = os.path.getsize(src)
    progress("Write", 0, size)
    if not struck("FAKE_REFUSE", start):
        end = size // 2 if struck("FAKE_SHORT", f"ws {start}") else size
        with open(emmc, "r+b") as f, open(src, "rb") as s:
            f.seek(start * S)
            while chunk := s.read(min(1 << 20, end - s.tell())):
                f.write(chunk.ljust(-(-len(chunk) // S) * S, b"\0"))        # the last sector is filled up
                if s.tell() % (64 << 20) == 0 and s.tell() < size:
                    progress("Write", s.tell(), size)
        progress("Write", size, size)
    print(f"Wrote {src} to sector {start}.")
elif args[0] == "send" and args[1].startswith("getstorageinfo "):
    info = '{"storage_info": {"total_blocks":15269888, "serial_num":%d}}' % number if number else "nothing"
    print("\n")
    print(f'<?xml version="1.0" ?><data><log value="INFO: {info}" /></data>'.replace('"', "&quot;").encode())
elif args[0] != "reset":
    sys.exit(2)
