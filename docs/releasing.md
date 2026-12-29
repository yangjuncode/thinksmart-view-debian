# Making a release

GitHub builds a release from its commit, tries it, and leaves it as a **draft**. Publishing is done by hand:

> tag, or start by hand → GitHub builds and tries → draft → the owner reads it, writes the notes, publishes

The workflow is [`.github/workflows/release.yml`](../.github/workflows/release.yml). It never publishes, and it never
moves or deletes a tag or a release.

## Steps

1. The commit is on GitHub and its CI is green.
2. Start it, in one of two ways:
   - **by hand**: Actions → Release → Run workflow, with the version (`v1.2.3`, or `v1.2.3-rc1` for a candidate) and
     the commit (empty: the head of the branch chosen there); or
     `gh workflow run release.yml -f version=v1.2.3 -f commit=<sha>`. There is no tag yet: GitHub makes it on that
     commit when the draft is published, so a build that comes out wrong leaves nothing behind;
   - **with a tag**: `git tag v1.2.3 && git push origin v1.2.3`.
3. Wait for the draft: about a quarter of an hour, and an hour or an hour and a half more when WPE WebKit has to be
   built (below). When a job fails for a reason that passes (a mirror that does not answer), "Re-run failed jobs" goes
   on from there, within a day: the files the jobs hand to each other are kept no longer.
4. Open the draft under [Releases](https://github.com/m0s4ik/thinksmart-view-debian/releases). Its notes are a
   skeleton: what is in capital letters is for a person to write, above all what was tried on a real device and what was
   not. A version with `-rc` is marked as a pre-release already.
5. Publish. Until then only people who can write to the repository see the draft, and `install.py` does not offer it.
   Its files are not secret, though: the repository is public, so for one day anyone with a GitHub account can download
   the same ones, image included, from the artifacts of the run.

To throw a draft away, delete it; then the same version can be built again. To take the image away at once, delete also
the artifacts of the run (at the bottom of its page). While a release or a draft of a version is there, the last job
refuses to make another: delete the old draft, then "Re-run failed jobs" on the new run makes the new one from the files
it has built already.

When the tag is new, publishing starts the workflow once more for it: it finds the published release and stops at once.

## What it builds, and what it takes

| Part | Where from |
|---|---|
| modules of `driver/`, camera DTB | built from source, by [`ci.yml`](../.github/workflows/ci.yml). `vcnl4000`, `venus-core`, `q6asm`, the DTB and the headers of all of them come from the kernel's source, cloned from `msm8953-mainline/linux` at the tag `v7.1.3-r0`: the tag must point to the commit written in `ci.yml` (and in `image/tests/qemu-kernel.sh`), or the build stops. The source attached to the release is of that commit too |
| Mesa | built from source, by `ci.yml` with `image/build-mesa.sh` |
| WPE WebKit | built from Debian's source package by `image/build-wpe.sh` on GitHub's arm64 machine, the one slow part (53 and 86 minutes in the first two runs, 7 GB of disk). The result stays in GitHub's cache while the script does not change and a release uses it at least once a week; what a run started from `main` leaves there serves every later run, what a tag's run leaves serves only that tag |
| lk2nd | built from source by `image/build-lk2nd.sh`; the result must be the one of [`image/lk2nd.sha256`](../image/lk2nd.sha256), byte for byte: that one has been started on a device. A new lk2nd changes the sum, after a try on a device |
| boot picture | made from `image/splash/debian.png`; must be the one in `image/rootfs` |
| kernel, its modules, firmware, UCM | **not built**: postmarketOS's packages, pinned by checksum in `image/fetch-parts-mirror.sh` ([kernel.md](kernel.md#without-a-device)), with an initramfs made from the packages of that day |
| Debian | the packages of that day |
| source of the kernel | **not made again**: the archive attached to v0.6, pinned by [`kernel/source.sha256`](../kernel/source.sha256). It holds the archive of `msm8953-mainline/linux` at `v7.1.3-r0`, postmarketOS's recipe for the package (`APKBUILD` and configuration, from pmaports) and the `.config`; its `README.txt` says so. With a new kernel, put the same things together again, attach them and change the sum |

The files of a release are always these seven: the image, lk2nd, the boot picture, the source of the kernel,
`packages.txt`, `parts-mirror-packages.txt` and `SHA256SUMS`.

## What it tries

- everything `ci.yml` checks: `shellcheck`, private data, the unit tests, what the setup does to a system;
- `image/verify.sh` on the finished image, as part of `image/build.sh`;
- [`image/tests/install-image.py`](../image/tests/install-image.py): `install.py` with the very files of the draft and a
  stand-in for `edl`, on a file that stands for the eMMC: `--dry-run`, an install, one over it, `--restore`; compared
  byte for byte;
- [`image/tests/boot-qemu.py`](../image/tests/boot-qemu.py): the image started in QEMU, first and second start, a
  service installed with `apt`, a damaged file system repaired. GitHub's arm64 machines have no KVM, so the processor
  is emulated. The kernel there is the same source with virtio in addition
  ([`image/tests/qemu-kernel.sh`](../image/tests/qemu-kernel.sh)).

In QEMU 1 or 2 starts in 100 stand still for two minutes in the first second (`udevd` of the initramfs falls over) and
then go on by themselves. The time limits leave room for that; the test says when it happened and does not fail for it.

**What no workflow tries**: the device. Sound, screen, touch, Wi-Fi, the camera, lk2nd starting, writing over EDL. For
that a candidate goes on a real ThinkSmart View first, and the notes say what was done.

## When it stops working

- **The kernel package has left the mirror** (`fetch-parts-mirror.sh` stops at a download): the mirror keeps only the
  current one. [kernel.md](kernel.md#without-a-device) says what a newer kernel needs. The files of the package are in
  the image of every release.
- **lk2nd comes out different**: Debian's `gcc-arm-none-eabi` has changed. Try the new one on a device, then change
  the sum.
- **Another file name or one more file**: `install.py` looks for the names (`RELEASE_FILES`), and `install` in the
  workflow counts seven.

The same steps work on any Debian machine, without GitHub: [install.md](install.md) builds the parts and the image, the
two scripts above say at their top how to run them.
