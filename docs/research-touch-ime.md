<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Chinese touch input on ThinkSmart View

Decision proposal for Debian trixie arm64, labwc, 800 × 1280. Source and package inspection only. No board test, ARM64 engine build or memory measurements yet.

## Decision

Start with a small fork of Debian's [wvkbd 0.15](https://sources.debian.org/src/wvkbd/0.15-1/) and embed the [MSIME engine C ABI](https://github.com/metasequoiaime/msime/tree/main/crates/engine-capi). Keep labwc and the [existing desktop](desktop.md). One process per desktop seat owns both the keyboard and the IM session. Initially support touch QWERTY with offline full Pinyin, English, numbers, punctuation, Backspace, Enter and a visible dismiss button. No hardware keyboard grab. Physical keyboard Chinese input would be a separate feature.

Two independent experiments decide whether to ship it. First demonstrate automatic visibility and a literal Chinese commit without any engine. Then benchmark the engine with no GUI. A failure in one should not require rewriting the other.

## Evidence and options

- In the cached Debian arm64 labwc 0.8.3-1 executable, strings show wlr_text_input_manager_v3_create, wlr_input_method_manager_v2_create, wlr_virtual_keyboard_manager_v1_create, wlr_layer_shell_v1_create and the preedit, commit, content type, activate and deactivate calls. This establishes compiled support. Confirm actual globals in the running compositor. The cached foot 1.21.0-2 executable also contains zwp_text_input_manager_v3. See [labwc 0.8.3](https://github.com/labwc/labwc/tree/0.8.3/src) and [foot](https://packages.debian.org/trixie/foot).
- wvkbd 0.15 [main.c](https://sources.debian.org/src/wvkbd/0.15-1/main.c/) already reserves space, avoids taking keyboard focus and supports manual toggling. [keyboard.c](https://sources.debian.org/src/wvkbd/0.15-1/keyboard.c/) sends virtual key events. The shipped protocol set lacks input-method-v2. Adding a Chinese key layout alone would leave focus detection, composition and candidate selection unsolved.
- The [Linux MSIME host](https://github.com/metasequoiaime/msime/tree/main/platforms/linux) offers Fcitx5 and IBus integration. [Fcitx5 OSK](https://github.com/fortime/fcitx5-osk) offers touch layouts with D-Bus integration. Its maintainer reports testing on KWin 6 and describes modifier workarounds. Keep this option if desktop hardware typing and XWayland coverage become priorities. Validate the complete combination on labwc before choosing it. Avoid running competing input-method-v2 clients on one seat.
- [Phosh OSK 0.46.0](https://sources.debian.org/src/phosh-osk-stub/0.46.0-1/src/phosh-osk-stub.c/) checks for zphoc_device_state_v1 before creating its surface. Its [completion selection](https://sources.debian.org/src/phosh-osk-stub/0.46.0-1/src/pos-input-surface.c/) appends a space. Porting requires changing these assumptions and implementing partial selections. A pipe completer alone is insufficient.
- If MSIME fails the resource or build gate, retain the frontend and test Debian [librime](https://packages.debian.org/trixie/librime1t64) with [Luna Pinyin](https://packages.debian.org/trixie/rime-data-luna-pinyin). Compare the same corpus and warm/cold memory before changing engines.

## Experiment A — automatic keyboard

Run inside the same labwc session. Use wayland-info if available or log only advertised interface names from the probe. Check zwp_text_input_manager_v3, zwp_input_method_manager_v2, zwp_virtual_keyboard_manager_v1 and zwlr_layer_shell_v1. Test a GTK4 entry and a button that commits 你好. This isolates the Wayland path. Do not log input payloads or enable protocol traces during real password entry.

Follow [text-input-v3](https://gitlab.freedesktop.org/wayland/wayland-protocols/-/blob/main/unstable/text-input/text-input-unstable-v3.xml) on the application side and [input-method-v2](https://gitlab.freedesktop.org/wlroots/wlr-protocols/-/blob/master/unstable/input-method-unstable-v2.xml) on the keyboard side.

1. Start hidden from [labwc autostart](../image/desktop-rootfs/root/.config/labwc/autostart). Remember pending activate, deactivate and content type until done. Count every done on the IM object for commit serials. Do not use the touch serial or engine revision for this.
2. On activation show the layer, reserve its height and retain application focus. Collapse the candidate strip for English and numeric fields. On deactivation invalidate composition immediately, delay only visual hiding by about 120 ms to avoid flicker between fields. Release exclusive space when hidden. Dismiss suppresses redisplay until reactivation or manual reopen. Tapping the same still-focused field may not trigger a new activation. Keep a Waybar toggle accessible.
3. Suppress automatic display on the launcher and provide a terminal manual mode where identifiable. A text-input activation is not proof of a finger tap. Autofocus, VNC and physical keyboards can also trigger activation. Test those paths. Without an active IM context offer manual raw keys only. No clipboard injection. On unavailable, retain the manual path.
4. Password and PIN take precedence over all language settings. Clear pending composition and candidates, skip the engine, learning and surrounding-text storage, use direct keys. Honor sensitive and hidden hints. For shell passwords and unmarked fields the keyboard cannot infer secrecy reliably. Default terminals to English with learning disabled. Test uppercase and punctuation with a synthetic Wi-Fi password.
5. During Chinese composition consume both press and release locally. Render Pinyin and candidates inside the keyboard, mirror preedit to compatible applications, commit only the engine output once, clear or refresh preedit in that transaction. Backspace edits Pinyin first. A first Enter during composition must not submit a form. Discard stale results on activation changes. Do not deliver old text into a new field.

## Experiment B — engine and data

The [C ABI 0.1.2 release](https://github.com/metasequoiaime/msime/releases/tag/msime-engine-capi-v0.1.2) lists Linux x86_64, macOS universal and Windows x86_64. Its matching quanpin 2.0.41 tarball is 55,795,054 bytes compressed. Verify SHA256SUMS and record extracted size. Pin the engine source, header and data together. Check the [manifest](https://github.com/metasequoiaime/msime/blob/main/crates/engine-capi/Cargo.toml) and [C example](https://github.com/metasequoiaime/msime/tree/main/crates/engine-capi/examples/c). Build on the host with a trixie arm64 sysroot, target linker and Rust toolchain compatible with the pinned workspace. Candidate build command from the checkout follows.

~~~sh
CC_aarch64_unknown_linux_gnu=aarch64-linux-gnu-gcc \
CARGO_TARGET_AARCH64_UNKNOWN_LINUX_GNU_LINKER=aarch64-linux-gnu-gcc \
cargo build --locked --release --target aarch64-unknown-linux-gnu -p msime-engine-capi
~~~

Check ELF architecture, target dependencies and ABI version. Run the example with absolute paths for read-only resources, private user data and cache. Ship the engine and data notices separately. Upstream lists MPL-2.0 for the engine, GPL-3.0 dictionary material and CC-BY-SA-4.0 counts. Review the actual data archive before redistribution. Keep user data out of images. The documented v1 C API covers full and double Pinyin. Nine-key input and touch correction require additional Rust integration.

Use one worker to own the engine. Load lazily on Chinese mode, keep UI responsiveness during initialization. Follow [the header](https://github.com/metasequoiaime/msime/blob/main/crates/engine-capi/include/msime_engine.h). Feed key_char, read state_get and candidate_get, pass the displayed revision and index to select. A selection may consume only part of the syllables. Refresh candidates instead of inserting the displayed label unconditionally. Carry a separate focus generation through each worker result. On exit free sessions and flush learning. Avoid unloading the shared library while background threads exist.

## Acceptance and image integration

| Test | Proposed pass criterion |
|---|---|
| GTK settings and NSGo | 30 focus transitions, no duplicate keyboard, stuck reservation or focus theft. Check bottom fields after resize and different input purposes. |
| Chinese | 你好世界, 西安 with an apostrophe, partial phrase selection, paging, mixed Latin, emoji around the caret, Backspace and switching apps mid-composition. No duplicate or misplaced commits. |
| Password and PIN | Synthetic credentials bypass the engine entirely, no candidate flashes or retained values. |
| Compatibility | Check native GTK, NSGo, Flutter, foot/Vim and XWayland separately. Record activation, preedit, commit and resize independently. Manual keys remain available where there is no text-input session. |
| Cost | Suggested warm P95 under 150 ms to first visible frame and 80 ms to candidates. Measure cold time separately, PSS before and after Chinese input, installed storage and idle wakeups on this A53. Compare with stock wvkbd. |

The local NSGo nightly 20261212 uses GTK text views and entries with input purposes in internal/platform/linux/editing.go. The [settings dialog](../desktop/src/thinksmart-settings.c) uses GtkPasswordEntry. Test these first. The image's [rofi runs under XWayland](desktop.md), so do not promise automatic Chinese input there. Test the actual installed launcher separately.

After both probes pass, add a selectable keyboard backend in [desktop/build.sh](../desktop/build.sh), [image/build.sh](../image/build.sh) and [image/verify.sh](../image/verify.sh). Keep the [existing toggle](../image/desktop-rootfs/usr/local/bin/thinksmart-keyboard) as the stable entry point. Route it to one keyboard instance in the labwc session. Verify the launcher watchdog, Home, screen blanking, VNC and restart. On failure stop the new client, restore the original toggle and autostart, release the layer and invoke stock wvkbd. No kernel, boot or partition changes.
