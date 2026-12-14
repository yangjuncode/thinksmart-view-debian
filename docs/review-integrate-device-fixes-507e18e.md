# Review of the integration branch with repair recommendations

**Fix the 4 P1 items before treating this branch as a daily-use flashing candidate.** The most direct impact: the USB setup entry point can stay unavailable forever, the Wi-Fi error page can echo the password, unplugging an input device can make the screen service spin, and callbacks can still touch old widgets after the settings window is closed.

| Item | Scope |
| --- | --- |
| Branch | `integrate-device-fixes`, at `507e18e` both locally and on the fork when reviewed |
| Baseline | `d172dce` of `origin/v0.6`. Including the fork's GTK ES1 fix: 27 commits, 70 files, 7501 insertions, 156 deletions |
| Diff | `git diff d172dce...507e18e` and `git log d172dce..507e18e --oneline`. Line numbers below are pinned to `507e18e` |
| Criteria | the user's requirements for a clean image, manual USB setup and unattended screen blanking, the hardware constraints in the handoff notes, the [repository rules](../AGENTS.md), the [install guide](install.md) and the [desktop notes](desktop.md) |
| Deliverable | `thinksmart-debian-20261214.img`, Debian 13.8 arm64, kernel 7.1.3-msm8953, Mesa 26.3.2-3, Chinese desktop, camera, web and AirPlay off |
| Method | static review of the key paths, build log re-reading, read-only mount of the finished image, local simulations. The target device was not touched, no audio was played and no real wireless network was joined |

P1 should be handled before delivery, P2 in the next integration round, P3 is a maintenance improvement. **Reproduced** means the result was observed with simulated input, **image** means the finished files or service relationships were checked, **static** means it was derived from the code. The acceptance methods in each item are goals for the follow-up fixes; they had not been executed yet.

## Spec: requirements and runtime behavior

### F01 · P1 · a late USB controller loses the setup entry point (reproduced)

- **Location**: [USB script](../image/rootfs/usr/local/sbin/thinksmart-usbnet) lines 5, 78-81, 106-122, [service unit](../image/rootfs/etc/systemd/system/thinksmart-usbnet.service) lines 6-13.
- **Trigger and impact**: the requirement is to configure NCM at boot and plug the cable at any time afterwards. Ordering after the udev service cannot guarantee that the USB device controller (UDC) is already registered. When `bind_gadget` returns 2, `set -e` makes the script exit before `rc=$?`. The unit does not retry, and nothing binds the gadget when the controller appears later. A clean image has no preseeded ssh key, so users depend on this entry point in particular.
- **Evidence**: locally, with the original `start` and `set -e` kept and the hardware operations replaced by empty functions, `bind_gadget` was made to return 2. The process exit code was 2 and the later statements did not run. Merely changing the exit code to success would still leave the gadget unbound.
- **Fix**: use device-ready events or a retry with backoff; distinguish a missing UDC, a successful bind and a permanent configuration error. The retry should reuse the configfs objects already created. Do not block NetworkManager and networkd, which are ordered after this service, indefinitely.
- **Acceptance**: simulate a UDC present at boot, appearing late, and never appearing. With a late UDC, `usb0` must appear without a reboot; with no UDC, the desktop and Wi-Fi must still come up. On hardware, also test plugging after a cold boot, booting with the cable attached, and repeated plug/unplug.

### F02 · P1 · a connection timeout shows the Wi-Fi password in the web page (reproduced)

- **Location**: [HTTP service](../image/rootfs/usr/local/sbin/thinksmart-usbsetup) lines 107-130, 196-209, 676-678.
- **Trigger and impact**: when the `nmcli` connection takes more than 35 seconds, the exception branch returns `str(exc)` directly, bypassing the later `hide` processing. The `TimeoutExpired` text contains the invocation arguments, and the web page shows this error. HTML escaping does not hide the content. No corresponding log write was observed.
- **Evidence**: `subprocess.run` was simulated to raise a `TimeoutExpired` containing a fictional placeholder, and the same placeholder was passed to `hide`. The returned error text still contained the placeholder. No real credentials were used.
- **Fix**: return fixed messages for timeout, missing program and general execution failure. Do not format the exception object or the whole command into the page. Re-read the connection state after a timeout to avoid falsely reporting a failure.
- **Acceptance**: cover success, nonzero exit, timeout and missing program with a fictional marker. Assert that the page, stdout and stderr never contain the marker, and that the timeout message still guides the user.

### F03 · P1 · unplugging an input device can make the screen service spin (static)

- **Location**: [screen daemon](../desktop/src/thinksmart-screen.c) lines 956-1005, 1201-1263, 1356.
- **Trigger and impact**: evdev is scanned only once at startup. After an open device is unplugged, `poll()` can keep returning `POLLHUP` or `POLLERR`. The loop only handles `POLLIN` on input descriptors and never closes or removes dead entries, so the next wait can return immediately. A reconnected device is not added to the input list either. Wayland idle notification may still work, so it cannot be inferred that all wakeups are broken.
- **Fix**: handle `POLLERR | POLLHUP | POLLNVAL` and `ENODEV` on reads, close the descriptor and clear the related key state. Tidy the list at the end of the dispatch round and discover new devices through device events or a bounded rescan. Keep the rule of not grabbing shared `EV_SW` devices.
- **Acceptance**: with a simulated descriptor hangup, verify that the next round blocks again. Repeatedly add and remove input devices, watching idle CPU, descriptor count, input wakeup and the combined-key state. The camera shutter and microphone switch events must not be swallowed.

### F04 · P1 · callbacks still touch old widgets after the settings window is closed (static)

- **Location**: [GTK settings](../desktop/src/thinksmart-settings.c) lines 366-384, 663-729, 904-951, 977-981.
- **Trigger and impact**: every `activate` creates a new window and a new `SettingsApp`, registering a permanent two-second USB refresh. A Wi-Fi rescan also creates a delayed callback. Closing one window while another exists keeps the main loop running. Old callbacks still hold pointers to destroyed widgets, which can cause GTK errors, crashes and duplicate `systemctl` calls. With a single window the process usually exits directly, so this is hard to observe.
- **Fix**: reuse a single window and route `--wifi` and `--usb` explicitly to the running instance. Store and remove timer IDs, use a `GCancellable` for asynchronous tasks, check in completion callbacks whether the window is still valid, and release the state only after the callbacks have ended. Freeing `SettingsApp` alone would leave existing callbacks dangling.
- **Acceptance**: start in turn from the settings, network and USB entry points and confirm the page switches correctly. Closing during a scan, closing during service startup, and repeated open/close cycles must produce no GTK criticals, and no refresh task may survive the close.

### F05 · P2 · two SSH host key generation services on first boot (image)

- **Location**: [image build](../image/build.sh) lines 417-419, 436-438, 576-582, [custom unit](../image/rootfs/etc/systemd/system/thinksmart-ssh-hostkeys.service) lines 6-14, [verification](../image/verify.sh) lines 548-555.
- **Evidence and impact**: the finished `ssh.service.wants` contains both Debian's `sshd-keygen.service` and `thinksmart-ssh-hostkeys.service`. Both run `ssh-keygen -A`, both ordered before ssh, with no ordering between them. The image has no `machine-id`, so a normal first boot satisfies the first-boot condition of the Debian unit. Two processes can generate the same set of files concurrently; no inconsistent keys were actually observed.
- **Fix**: designate a single generator. If missing files should also be filled in on non-first boots, keep the custom unit and mask the duplicate in the image. Check the ssh dependencies and failure handling at the same time.
- **Acceptance**: read-only check that only one generation path is active. In isolation verify the first generation, that a second boot changes nothing, that one missing file gets exactly one replacement, and that ssh still refuses password logins.

### F06 · P2 · inconsistent exit behavior on completion or disconnection (static)

- **Location**: [HTTP service](../image/rootfs/usr/local/sbin/thinksmart-usbsetup) lines 711-735, 759-765, [unit](../image/rootfs/etc/systemd/system/thinksmart-usbsetup.service) lines 11-16.
- **Trigger and impact**: after the completion marker is written, the success page is sent first and the stop is scheduled afterwards. If the browser closes at that point and the write raises, a completed but still running service can be left behind. Another scenario is clicking start and unplugging at the same time: the startup check returns 2 and `Restart=on-failure` starts it again. Unplugging during normal operation is handled by the monitor thread and exits correctly.
- **Fix**: once the marker is durably written, use `finally` to guarantee the scheduled exit. Define a missing host as a normal stop, or do not retry that exit code. Since startup is manual anyway, automatic restart can also be dropped and the settings page can report the failure.
- **Acceptance**: simulate a failing success-page write, a failing marker save, disconnection at the instant of startup and disconnection while running. A failed save may be retried; after success or disconnection the service stops, and plugging in again does not start listening automatically.

### F07 · P2 · no way to initialize with no desktop and no preseeded management (static)

- **Location**: [build parameters](../image/build.sh) lines 197-202, 249-256, 422-432, [install guide](install.md) lines 155-165, 182-198.
- **Trigger and impact**: merely changing the default configuration to `DESKTOP=0` loses the settings entry point, the local root password and a usable ssh key at once. Even with USB networking working, the setup service cannot be started as documented. Preseeding Wi-Fi by itself does not solve the management entry problem.
- **Fix**: for the combination of no desktop, no key, no console password and no custom initialization script, fail the build with a clear diagnosis. Keep an option for deliberately building an unmanaged image. Do not enable ssh password login or an automatically running HTTP server because of this.
- **Acceptance**: cover five input groups: default desktop, headless with a key, headless with a console password, headless with a custom script, and no management at all; document who initializes the device in the last two cases.

### F08 · P2 · leading and trailing spaces of Wi-Fi names are altered (static)

- **Location**: [HTTP service](../image/rootfs/usr/local/sbin/thinksmart-usbsetup) lines 192-204, 676-678, compare the [GTK connection logic](../desktop/src/thinksmart-settings.c) lines 756-781.
- **Impact and fix**: both scan results and manual input go through `.strip()` before reaching `nmcli`, so legal leading/trailing spaces are lost and the connection can fail or pick another name. Keep the original SSID and validate only the byte length and unsupported control characters.
- **Acceptance**: with a mocked `nmcli` check the passed name, covering leading/trailing spaces, Chinese, colons, backslashes and the 32-byte boundary. Two names differing only in spaces must stay distinguishable.

## Standards: delivery rules and maintainability

### S01 · P2 · the delivered image contains build-machine bytecode (image)

- **Location**: [build script](../image/build.sh) lines 387-391, 668-669. The copy rule collects regular files of the template directories and only ignores `.in`; the Git ignore rules take no part in the filtering.
- **Evidence**: read-only mount of the finished second partition confirmed `/usr/local/sbin/__pycache__/thinksmart-usbsetupcpython-314.pyc`. The image runs Python 3.13. What had been cleaned earlier was the source directory, and the cleaning happened after the image copy. There is no evidence that the bytecode contains personal credentials.
- **Fix**: both rootfs templates share one copy rule skipping `__pycache__`, `.pyc` and `.pyo`. Source tests use `python3 -B` or in-memory compilation, and the verification checks the project's install directories while not rejecting the distribution's own bytecode. Rebuild after the fix; do not rewrite the already verified image in place.
- **Acceptance**: place a harmless bytecode sample in a temporary template, confirm the scripts and translations are still installed and the sample does not enter the final image. Re-verify the image and the compressed copy.

### S02 · P2 · the default install steps miss the desktop build (static)

- **Location**: [install guide](install.md) lines 136-165, [agent notes](../AGENTS.md) lines 41, 60, [build prerequisites](../image/build.sh) lines 197-202.
- **Impact**: the project requires following the install guide step by step. A user who only completes the six base artifacts listed there hits an early exit with the default `DESKTOP=1` because the four desktop artifacts are missing. The configuration example has a comment, but the main flow lacks the corresponding step.
- **Fix and acceptance**: in step 5 of the install guide link the [desktop cross-build](desktop.md#building), spell out `./desktop/build.sh` or where the CI artifacts are unpacked, and list the three executables and the Chinese `.mo`. Document the headless initialization conditions at the same time. From a fresh working directory follow the document once, checking that the artifacts are complete before building.

### S03 · P2 · image verification cannot prove all clean defaults (static)

- **Location**: [verification script](../image/verify.sh) lines 448-451, 540-566. The current checks allow root to have a password set or be locked, Wi-Fi is checked only by one fixed file name, and the manual service is only excluded from the links of one boot target.
- **Impact**: private preseeded images and clean images share the verification logic, so `VERIFY OK` alone cannot distinguish these states. A separate read-only check this time confirmed that root is locked without a password hash and the NetworkManager connections directory is empty.
- **Fix and acceptance**: the build passes the expected preseed state explicitly, and a standalone verification run gets a clean mode. Check that the root line exists and matches the expectation, enumerate all Wi-Fi connections, and confirm the HTTP unit has no automatic start dependency. With temporary test trees add a second connection file, an unexpected password state and start links under other targets, verify each fails, and the output must not print contents.

### S04 · P3 · the audio patch documentation lags the actual build (static)

- **Location**: [q6asm README](../driver/q6asm/README.md) lines 19-32, 49-53 and [CI](../.github/workflows/ci.yml) lines 157-171.
- **Impact**: the build wildcard already applies 0004-0006, but the documentation and the key source assertions still mainly cover the first three patches. Later upgrades cannot easily tell the origin and verification state of the capture requeue, partial setup teardown and DSP buffer index checks.
- **Fix and acceptance**: per patch fill in the origin, applicable version, relationship with 0003 and test scope. In CI verify the complete patch sequence and that both modules build together. Separately schedule full-duplex repeated start/stop, pause/resume and capture interruption regressions on hardware, keeping the not-yet-verified-on-device marking.

## Verified behavior and remaining risks

| Subsystem | Evidence in hand | Still to verify |
| --- | --- | --- |
| USB and first setup | build checks pass, networkd provides DHCP without a default route or DNS, NM ignores `usb0`. Earlier local HTTP tests covered exit after completion and login rate limiting | enumeration on hardware, host lease renewal, page startup and unplug timing. The open first-access condition is computed when the process starts, and the current flow stays open until completion is clicked: the documentation should make this point in time explicit |
| Identity and recovery | the image has no preseeded Wi-Fi, authorized keys, fixed machine-id or ssh host private keys. SHA256 and gzip checks pass | whether the first-boot wizard has interaction, ssh generation timing, identity independence of two devices. It has not been disproved that the hardware can get stuck in the first-boot wizard |
| Display and keys | desktop, screen service, Chinese locale directories and QEMU startup checks pass. Headless Wayland blanking and input wakeup are on record | proximity thresholds enter 55, exit 42 by default: test a person staying still, leaving, ambient light changes and touch wakeup. Confirm the combined keys do not affect the shared switches |
| Graphics and memory | this image selects Mesa 26.3.2-3, EGL, GBM and GLES loading pass. zram has a GPU eviction precondition check | the fallback when the real GMEM does not fit, long-term memory pressure and GPU stability. Verifying library loading alone cannot prove correct rendering |
| Audio and device tree | build checks include the q6asm module pair, the DMIC module and the baseline DTB with a pinned hash. CI applies the DMIC patch before the camera one | the actual improvement of 2.4 MHz on DMIC1 noise, full-duplex restart stability. The camera combination was not built this time, so the camera cannot be considered passing |

## Recommended commit order and delivery gates

1. **Fix usability first.** F01, F02, F03, F04 as one commit each, every commit with its simulated regression. The USB scripts and the screen service are independent of each other: avoid folding them into one big change.
2. **Then fix lifecycle and configuration boundaries.** F05, F06, F07, F08 committed separately. First decide the single key generator for first boot, then update the verification assertions. Keep the interaction of the user manually starting HTTP.
3. **Tighten the build and verification.** S01 and S03 in separate commits, S02 and S04 updating the install and audio documentation respectively. Build once with the default desktop and once with an explicit headless configuration, the latter with a temporary test configuration that is not published.
4. **Freeze the candidate.** Run ShellCheck, the private data check, the gettext checks, the desktop cross-build and the QEMU self-tests. Build with a clean working tree, confirm the commit number recorded in the image, re-check the identity state, service dependencies and file list read-only, and finish the SHA256 and gzip verification.
5. **Hardware acceptance separately.** Only after the user confirms. Where writes are involved follow the [install guide](install.md) and the full backup requirements, confirming each operation one by one. This report does not authorize flashing, rebooting or playing test audio.

8 requirements/runtime problems and 4 delivery/maintenance problems recorded in total. Prioritize the late USB readiness and the Wi-Fi error echo, and include the confirmed image-carryover files in the acceptance of the next build.
