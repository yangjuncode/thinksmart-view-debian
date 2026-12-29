# The boot picture

The first thing on the screen after power is a picture drawn by the device's first bootloader: from the factory, the
Lenovo logo. It can be replaced. The image comes with a tool for it and with one neutral picture (the Debian swirl on
black, with the project's name in small letters); nothing replaces the picture by itself.

Tested on one device (Himax panel): the neutral picture shows at power-on in place of the logo. lk2nd then writes
its board name and version at the bottom of the screen, over the picture; the lk2nd built by
[`image/build-lk2nd.sh`](../image/build-lk2nd.sh) leaves the screen alone (`LK2ND_QUIET=1`, the default; booted on
that device). Later the initramfs's "NOTE: Skipping framebuffer ..." lines used to show for a moment when the
display driver loaded: `thinksmart-clear-console.service` clears the console before that. Not known: whether the bootloader takes a picture larger than the factory one (120 KB packed).

## What it is

The picture is in the `splash` partition (11 MB), 4096 bytes in. The first 4096 bytes hold a table the tool never
touches. Then:

- a 512-byte block: the text `SPLASH!!`, then four little-endian 32-bit numbers: width (800), height (1280),
  type (1: packed), length of the pixels in 512-byte blocks;
- the pixels, three bytes each (blue, green, red), packed row by row in runs: a count byte with the top bit set
  repeats the next pixel `(count & 127) + 1` times; a count byte without it is followed by `count + 1` different
  pixels.

The panel is 800 × 1280 and mounted on its side, and the bootloader does not turn anything: a picture drawn for the
device as it stands (1280 × 800) is stored turned a quarter turn. Nothing in the boot depends on the picture.

## Replacing it

On the device, as root:

```sh
thinksmart-splash status          # what is there now
thinksmart-splash write debian    # the neutral picture; the first write keeps a copy of the original
thinksmart-splash restore         # the original back
```

The copy of the original is the whole partition, in `/var/lib/thinksmart/splash-original.img`; later writes do not
replace it. Keep a second copy off the device (the EDL backup of [flashing.md](flashing.md) has one too). `write`
refuses a file that is not a picture of the panel's size, checks what it wrote by reading it back, and leaves the
first 4096 bytes alone.

## Your own picture

On a computer with Python and Pillow (`python3-pil` on Debian), from this repository:

```sh
image/tools/make-splash.py picture.png my.splash     # picture.png: 1280x800 (it is turned for you) or 800x1280
image/tools/make-splash.py --decode my.splash check.png
```

Copy `my.splash` to the device and run `thinksmart-splash write my.splash`. Flat colours pack best; a photograph
can be several megabytes, which has not been tried. Do not put a logo there that is not yours to use.

## The neutral picture

[`image/splash/debian.png`](../image/splash/debian.png) is the source of
`/usr/local/share/thinksmart-splash/debian.splash`: the Debian Open Use Logo (without the word "Debian"), small, on
black, and "ThinkSmart View Debian" in small grey letters at the bottom (DejaVu Sans). The logo is Copyright 1999 Software in the Public Interest, Inc., under LGPL-3.0-or-later or CC BY-SA 3.0, at
your option ([debian.org/logos](https://www.debian.org/logos/)). This project is not affiliated with Debian.
