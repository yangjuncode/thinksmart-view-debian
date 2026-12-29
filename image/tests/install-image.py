#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 Andrea Mattera
"""image/tools/install.py, as a program, with the real files of a release, on a file that stands for the eMMC.

    image/tests/install-image.py RELEASE-DIR [WORK-DIR]

RELEASE-DIR holds the files as they are attached to a release, SHA256SUMS too. In place of edl there is fake-edl.py. It
picks and checks the files as if they came from GitHub, then: a run with --dry-run (nothing is written), an install from
Lenovo's partition table, one more over it, and the way back with --restore; after each the "eMMC" is compared byte for
byte. Nothing here needs a device, or root.

The installer looks on USB for a device in EDL mode, so run it where /sys/bus/usb/devices is a made-up one:

    mkdir -p usb/1-1; echo 05c6 > usb/1-1/idVendor; echo 9008 > usb/1-1/idProduct
    docker run --rm -v "$PWD/usb:/sys/bus/usb/devices:ro" -v "$PWD:/src:ro" -v RELEASE-DIR:/release:ro \\
        python:3.13-slim python3 -B /src/image/tests/install-image.py /release

It takes about 15 GB of disk in WORK-DIR (default: a temporary directory).
"""
import gzip
import hashlib
import os
import pathlib
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from test_install import inst, stock_table  # noqa: E402

S = inst.SECTOR
problems = []


def check(what, good):
    print("  ok   " if good else "  FAIL ", what, flush=True)
    if not good:
        problems.append(what)


def digest(f, size=None):
    h, left = hashlib.sha256(), size if size is not None else 1 << 62
    while left and (data := f.read(min(1 << 22, left))):
        h.update(data)
        left -= len(data)
    return h.hexdigest()


def digest_at(path, sector=0, size=None):
    with open(path, "rb") as f:
        f.seek(sector * S)
        return digest(f, size)


def fetched(release, folder):
    """What the installer takes from a release with these files; the network is this directory."""
    assets = [{"name": p.name, "browser_download_url": p.as_uri()} for p in pathlib.Path(release).resolve().iterdir()]
    inst.http_json = lambda url: {"tag_name": "under-test", "assets": assets}
    return inst.fetch_release("under-test", folder)


def main(release, work):
    os.chdir(work)
    files = fetched(release, os.path.join(work, "thinksmart-backup"))
    check("the installer finds the image, lk2nd and the boot picture, and their checksums are right",
          sorted(files) == ["image", "lk2nd", "splash"])
    emmc = os.environ["FAKE_EMMC"] = os.path.join(work, "emmc")
    with open(emmc, "wb") as f:                                      # sparse: Lenovo's table, and something in persist
        f.truncate(inst.TOTAL * S)
        f.write(stock_table())
        f.seek(5238784 * S)
        f.write(b"old persist")
    before = digest_at(emmc)
    with gzip.open(files["image"]) as g:
        image = digest(g)
        size = g.tell()
    check("the image fills the system partition", size == inst.SYSTEM_SECTORS * S)
    named = [x for what, path in files.items() for x in ("--" + what, path)]

    def install(*args):
        print("== install.py", " ".join(a for a in args if a not in named), flush=True)
        r = subprocess.run([sys.executable, "-B", os.path.join(HERE, "..", "tools", "install.py"), "--edl",
                            f"{sys.executable} {os.path.join(HERE, 'fake-edl.py')}", *args],
                           text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL)
        check("it ends well", r.returncode == 0)
        if r.returncode:
            print(r.stdout.replace("\r", "\n")[-4000:])

    def written():
        check("the image is in the system partition, byte for byte", digest_at(emmc, inst.SYSTEM_START, size) == image)
        ours = inst.blob(inst.GPT_MAIN, inst.GPT_MAIN_SHA)
        with open(emmc, "rb") as f:
            check("the partition table is ours", f.read(len(ours)) == ours)
        parts = inst.parse_gpt(ours)[1]
        for what, sector in (("lk2nd", inst.by_name(parts, "boot")[1]),
                             ("splash", inst.by_name(parts, "splash")[1] + inst.SPLASH_OFFSET)):
            check(f"{what} is in its partition",
                  digest_at(emmc, sector, os.path.getsize(files[what])) == digest_at(files[what]))

    install("--dry-run", *named)
    check("--dry-run writes nothing", digest_at(emmc) == before)
    install("--yes", *named)
    written()
    install("--yes", *named)
    written()
    install("--yes", "--restore", "thinksmart-backup")
    check("the eMMC is as it was before", digest_at(emmc) == before)
    print("INSTALL OK" if not problems else f"INSTALL FAILED: {len(problems)} checks")
    return 1 if problems else 0


if __name__ == "__main__":
    if len(sys.argv) not in (2, 3):
        sys.exit(__doc__)
    if len(sys.argv) == 3:
        os.makedirs(sys.argv[2], exist_ok=True)
        sys.exit(main(os.path.abspath(sys.argv[1]), os.path.abspath(sys.argv[2])))
    with tempfile.TemporaryDirectory(prefix="install-image.") as d:
        sys.exit(main(os.path.abspath(sys.argv[1]), d))
