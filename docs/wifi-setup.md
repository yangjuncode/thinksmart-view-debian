# Wi-Fi setup

Since v0.6 every image has `thinksmart-setup`: when the device has **no saved Wi-Fi network** at boot (an image built
without `WIFI_SSID`), it opens its own Wi-Fi network with a web page, and a phone or a computer sets it up from there,
one step at a time: network, login, applications. Each step is checked before the next one. It can also be started on
demand on a device that already has a network. An image built with `WIFI_SSID` does not open it at boot, but it does
after 10 minutes without any network, unless `OFFLINE_MINUTES` is 0 ([below](#starting-it-on-demand)).

<table>
<tr>
<td><img src="images/setup-waiting.png" alt="The screen at the first start: join the Wi-Fi of the setup or scan the QR code, open the page, enter the code"></td>
<td><img src="images/setup-wifi.png" alt="The page was opened: the list of what is left, the Wi-Fi first"></td>
</tr>
<tr>
<td><img src="images/setup-finish-installing.png" alt="Network, login, name and time zone are done; the application is being installed, with what its installer is doing"></td>
<td><img src="images/setup-ready.png" alt="Ready: how to log in with ssh"></td>
</tr>
</table>

<sub>The four screens from the first start to the end, with made-up data: drawn from the program's own output
(<code>thinksmart-setup render</code>) with the console's font, not photographed.</sub>

**What is tested.** Measured by hand on one device (QCA9379, `ath10k_sdio`, NetworkManager with wpa_supplicant): the
radio runs the setup access point and stays a client **at the same time**. With an access point on `ap0` (2.4 GHz):
searching on `wlan0` works; joining a 5 GHz network takes about 3 s and the access point stays (channel 6 with channel
44; the driver allows two channels); a wrong password fails after about 30 s and the access point stays; a phone got
an address from it and answered pings while `wlan0` was connected. The whole setup has been done from an iPhone on that
device. At every push the tests in `image/tests/` run the steps, the page and the screens with a made-up system and a
made-up NetworkManager, and, in a container, what the setup does to a system for real: the login with `sudo` and ssh,
the firewall, the DNS and the web server. **The radio is in none of them.**

The idea and the open network with a code on the screen come from
[casdr/thinksmart-view-kiosk](https://github.com/casdr/thinksmart-view-kiosk) (MIT), which has the same setup for its
Firefox kiosk; the code here is our own.

## The steps

0. **Code.** A random 6-digit code is on the device's screen only; the page asks for it first.
1. **Wi-Fi.** The networks around, strongest first ("search again", or "other network" for a hidden one), and the
   password. The device tries it at once while the page waits. If it does not work, the page says why and only the
   password has to be corrected. A device that already is on a network offers to keep it. The network is saved as soon
   as it works.
2. **Login.** First the user name, then how that user logs in: a password, the SSH keys of a GitHub account (the
   device looks the name up while it is typed: "2 keys found", "there is no GitHub user ...") or a pasted SSH key.
   Mandatory on a device that nobody can log in to (a generic image), otherwise it can be left as it is.
3. **Applications.** A card for each application the image knows, with a tick box: its latest stable release, or, with
   the box under "advanced", a [release candidate](#release-candidates). Under "details" the host name and the time zone
   (the browser's; if the device does not know it, the page says so and opens the box).
4. **Finish.** Now the login, the name, the time zone and the applications are done in this order, with the same lines
   on the page and on the screen. If one fails, the reason is shown, with "retry", "change it" and, except for a login
   the device needs, "finish without it"; what is already done stays done. At the end: the `ssh` line and the address.
   The setup network turns off a minute later.

The position is kept on the device, not in the page: a page that is reloaded, or closed and opened again, goes on where
it was (a browser without the session asks for the code again: it stays at the bottom of the screen).

## How it works

- **Start.** At boot `thinksmart-setup-boot.service` runs `thinksmart-setup-needed`, a few lines of sh that look
  for a Wi-Fi client profile among NetworkManager's keyfiles (`/etc/NetworkManager/system-connections`,
  `/usr/lib/NetworkManager/system-connections`; access point profiles do not count). With one, the unit is skipped
  and that is all (about 15 ms of sh, off the critical chain; Python is not started). Without one, it starts
  `thinksmart-setup.service`. It also does when `/var/lib/thinksmart-setup/unfinished` exists: the setup was cut short
  (a power cut) after it had saved a network and before anybody could log in.
- **Access point.** An open network **`thinksmart-setup-xxxxxx`** (the last six hex digits of the Wi-Fi MAC) on an
  interface of its own, `ap0` (`iw dev wlan0 interface add ap0 type __ap addr ...`), so `wlan0` stays free to search,
  try and keep networks. Its MAC address is `wlan0`'s with the "locally administered" bit set: with the same one the
  kernel refuses to bring it up ("Name not unique on network"). NetworkManager needs up to 12 s to take the new
  interface; then it runs the access point from an in-memory profile (gone at reboot): 2.4 GHz, channel 6 (channel 1 if
  that does not start), `ipv4.method shared` with the address **10.42.0.1/24** (NetworkManager runs dnsmasq for DHCP and
  DNS: the image has `dnsmasq-base`, the program only), no IPv6. If `ap0` or the access point does not start after three
  tries, the screen says why and it is tried again every 30 s. **A radio that cannot be access point and client at once
  is not supported**: there is no second way for it.
- **Code.** A right code gives the browser a random session cookie (`HttpOnly`, `SameSite=Strict`), good only from the
  address the phone has at that moment. After **5 wrong codes** the screen shows a new code and no code is accepted for
  30 s.
- **Page.** `http://10.42.0.1/` (any other name or path redirects there, and the page answers under that address
  only; with `/etc/NetworkManager/dnsmasq-shared.d/thinksmart-setup.conf` every name resolves to the device, so phones
  and computers that look for a captive portal usually open the page by themselves; no other question is answered, nor
  asked to the network the device is on). One self-contained HTML page, English, no external resources.
- **Joining.** The network is tried with an in-memory profile; the password goes into that keyfile (0600), never on a
  command line. When it connects (60 s at most), `nmcli connection modify` saves it to
  `/etc/NetworkManager/system-connections` as the image's own profile is (autoconnect, priority 100,
  the fixed MAC of an older profile if it had one) and older profiles of the **same network name** are deleted. Other
  saved networks stay. When it does not, the profile is deleted and the device goes back to the network it was on.
- **GitHub.** The device reads `https://github.com/<name>.keys`, nothing else, without following redirects (64 KB and
  40 s at most, 30 names in 5 minutes). It has no clock that survives without power: right after joining, the time may
  be wrong until it comes from the network (seen on a device: 47 minutes off), and then no certificate is valid. So
  the first question waits up to 20 s for the time, and if it is still not there the page says so and asks again by
  itself; it never says "no such user" for that.
- **Login.** The user is created like a Raspberry Pi's first user: a home, `sudo` without a password prompt, the
  groups for sound, video and input (`useradd`; the password through `chpasswd`'s input; keys appended to the user's
  `authorized_keys` unless they are there). A login password also switches on ssh logins with a password
  (`/etc/ssh/sshd_config.d/10-thinksmart-setup.conf`; the firewall lets only the LAN reach ssh). Root stays locked.
- **Time limit.** With a saved network and a login, the setup closes after **15 minutes** without anything done on the
  page. Without either it stays up: closing would leave a device that nobody can reach.
- **Leaving.** `systemctl stop thinksmart-setup` at any time: access point, `ap0` and firewall rules gone.
  `ExecStopPost` runs `thinksmart-setup cleanup`, so a killed or crashed run leaves nothing either. The service restarts
  after a crash (10 s), from the first step; a network that was saved is kept. The list of the addresses given to phones
  is thrown away at every start and at the end.

Nothing of it runs once it has ended, but for a look at the network once a minute ([below](#starting-it-on-demand)).

## Starting it on demand

```bash
systemctl start thinksmart-setup     # the current Wi-Fi connection stays
systemctl stop thinksmart-setup      # leave it
thinksmart-setup status              # prints /run/thinksmart-setup/state.json, or "not running"
```

An application starts it the same way (as root, or through its own root helper).

**No key press in the system.** casdr's kiosk starts the setup with Volume Up held for 5 seconds. Here the volume
keys belong to the applications: they already read `gpio-keys` for the volume, sleep and their own gestures, and
a system daemon reading the same input device would run all the time (the image has no daemon that sits idle for this)
and could clash with what an application does with a long press. An application that wants a key, a menu entry or a
gesture for it runs `systemctl start thinksmart-setup`.

**When the saved network stays away** (moved house, new router, new password), the device starts the setup by
itself: `thinksmart-setup-watch.timer` looks once a minute, and after **10 minutes without any network** (Wi-Fi or
Ethernet; `OFFLINE_MINUTES` in `/etc/default/thinksmart-setup`, `0` turns it off) it starts the service.
NetworkManager goes on trying the saved network meanwhile: if it comes back before anybody has opened the page, the
setup closes by itself. Wi-Fi switched off on purpose
(`nmcli radio wifi off`) and time spent suspended do not count. The logic is covered by unit tests; it has not
been watched on a device through a real outage.

## On the screen

The system has no graphical interface, so the instructions go to a text console: **virtual terminal 8** (logind
starts login prompts only on 1-6), turned for the stand: the panel is 800×1280 portrait and the device stands in
landscape. The kernel's console cannot turn here (`CONFIG_FRAMEBUFFER_CONSOLE_ROTATION` is off in the device's
kernel, and writing `fbcon/rotate` does nothing), so the program draws the same grid of characters as pixels on
`/dev/fb0`, turned, with the console's own 8×16 font: **160×50 characters**, about 0.3 s for a whole screen; after the
first one only the part that changes is drawn. The colours are the page's: white on black, Debian's red in small marks,
amber for an error, green for what is done. As long as there is no framebuffer it falls back to plain text on the
console, not turned (100×80). The service switches to the terminal, and back to the previous one when it ends.

The QR code (`WIFI:T:nopass;S:thinksmart-setup-xxxxxx;;`, which cameras offer to join) comes from `qrencode`
(version 3 at error correction M, 29 modules) and is drawn with two character cells per module, so each module is a
16×16 pixel square: 33×33 modules with the quiet zone = 528 pixels, about 7 cm on the panel. The unit test decodes it at
both console sizes.

The first screen is the first picture [above](#wi-fi-setup) (`thinksmart-setup render --plain` prints it as text). Then the
steps, with the page's words. While a network is tried (the mark `[|]` turns), and during the last step:

```
      ThinkSmart View setup


      [✓] page opened

      [|] wifi        trying Home

      [ ] login

      [ ] apps



      http://10.42.0.1/   code 482915   Wi-Fi thinksmart-setup-a1b2c3
```

```
      ThinkSmart View setup


      [✓] wifi        Home

      [✓] login       alex, 2 keys

      [✓] name        kitchen-display

      [✓] time zone   Europe/Berlin

      [|] apps        home-companion
                      downloading v0.6.0
                      ###############+++++++++++++++++++++++++  38%



      http://10.42.0.1/   code 482915   Wi-Fi thinksmart-setup-a1b2c3
```

`thinksmart-setup render --state NAME` prints any of them, without Wi-Fi (an unknown name lists them). The check mark is
drawn as the console font has it: the kernel's built-in font has none, so a square root sign (√) stands for it, and an
`x` where that is missing too.

**An application that shows its own picture keeps the screen.** With `CONSOLE=auto` (the default) the console is
used only when no program is DRM master (`/sys/kernel/debug/dri/*/clients`; KMS programs often leave the terminal in
text mode, so that alone does not tell) and the terminal is not in graphics mode. Otherwise, and with `CONSOLE=off`,
the application shows the setup itself from the state file. One that takes the screen while the setup is open (the last
step has just installed it) keeps it too; if it stops before the setup ends, the setup draws its screen again.

Settings in `/etc/default/thinksmart-setup`: `CONSOLE` (`auto`, `off`, `force`), `CONSOLE_VT`, `CONSOLE_ROTATE` (`3`:
the panel's top at the person's right, as on the ThinkSmart View's stand; `1`: at the left; `0`: plain text, not
turned), `FALLBACK_MINUTES`.

**On a `DESKTOP=1` image the desktop owns the screen and does not draw the setup yet**: labwc is DRM master, so the
setup keeps its access point and page but cannot show the code and QR code (root can still read them with
`thinksmart-setup status`). Configure Wi-Fi from the desktop's settings instead, or use the USB setup server
(**Settings → USB**); the phone flow is meant for the headless image (`DESKTOP=0`), where the setup draws on
`/dev/fb0` as described here.

## When nothing else is on the screen

Once the setup has ended, and at every start, the screen shows the device's status, turned as the device stands
(`thinksmart-console.service`, in place of `getty@tty1`; [on a picture of the device](images/thinksmart-view-status.png)):

```
ThinkSmart View kitchen-display

[✓] wifi        Home
[✓] address     198.51.100.7
[✓] login       alex

✓ ready

log in from a computer on the same network
$ ssh alex@kitchen-display.local
$ ssh alex@198.51.100.7

Another network or account: sudo systemctl start thinksmart-setup
```

- The status is drawn again when the Wi-Fi connection changes (NetworkManager's dispatcher sends `SIGUSR1` to
  `/run/thinksmart-console.pid`) and when the setup ends.
- For the first 40 seconds after power on a saved network that is not there yet is `connecting`, not a fault: an
  application usually takes the screen before the Wi-Fi is up.
- `root` is one of the logins when it gets in over ssh, as in an image built with `SSH_AUTHORIZED_KEYS_FILE`.
- Without a network, and when nobody can log in, the screen says what opens the setup on this device: a restart, when
  there is no saved network or the last setup did not get as far as the login; otherwise `OFFLINE_MINUTES` without the
  saved network.
- It asks for no name, because there is no keyboard: the device has none, and with this kernel its USB port takes none
  ([hardware.md](hardware.md)). A login waits there all the same, for an application that brings a keyboard of its own
  (`uinput`): the name typed is handed to `login`, which wants a password, and after the session the terminal starts
  afresh. Tested on one device with such a keyboard (log in, a command, log out, a wrong password).
- The kernel's console cannot be turned on this device (no `CONFIG_FRAMEBUFFER_CONSOLE_ROTATION`), so the terminal is
  `fbterm` (164 kB) with DejaVu Sans Mono, turned by `CONSOLE_ROTATE` like the setup's own screens.
- An application that takes the screen (KMS) covers it, and when the application stops it is there again. The kernel
  draws its own text then, an empty screen; `thinksmart-console-back` sleeps until the kernel says that it has done so
  (no processor time, about 5 MB of memory), and has `fbterm` draw what was there. Tested in a virtual machine with a
  screen, not on a device yet.
- An application that draws on `/dev/fb0` by itself has to keep the status away: `fbterm` draws there too, at every
  change of the network. With `Conflicts=thinksmart-console.service` in the `[Unit]` section of its unit and
  `ExecStopPost=-+/usr/bin/systemctl --no-block start thinksmart-console.service` in `[Service]` there is no status
  while it runs, and there is one again when it stops.

## State file (for applications)

`/run/thinksmart-setup/state.json` (mode 0644) exists while the service runs and is replaced atomically on every
change; it is removed when the service ends. `version` changes when a field changes its meaning (1 was the setup
before the steps):

| Field | |
|---|---|
| `version` | `2` |
| `state` | `starting` (waiting for the Wi-Fi device, opening the setup network), `waiting` (nobody has entered the code yet: show `ssid`, `wifi_qr`, `url`, `code`), `active` (the steps: show `checklist`), `finishing` (the last step is running), `failed` (a part of it failed: the page offers to retry), `ready` (done; the service ends a minute later), `error` (the setup network did not start: `error` says why, tried again every 30 s) |
| `step` | `code`, `wifi`, `login`, `apps` or `finish` |
| `checklist` | the lines to show from `active` on, in order: `label`, `state` (`pending`, `waiting` for the person, `active`, `done`, `error`, `skipped`), `text`, `detail`, `error`, `percent` (of a download: a number, or `null` for everything else and when the size is not known) |
| `away` | `true` while nobody is on the setup network in the middle of the steps (`active`, `failed`): show the way in again. The Wi-Fi driver counts who is there; with one that cannot (the Echo Show's lists nobody, without an error) it is who asks for the page or answers to ARP, and it takes up to a minute to notice that a phone has gone |
| `ssid` | name of the setup network (empty when it is not up) |
| `address`, `url` | `10.42.0.1` and `http://10.42.0.1/` while it is up |
| `wifi_qr` | the text to put in a QR code to join the setup network |
| `code` | the 6 digits to show (empty when the setup network is not up); still useful after `waiting`, when the page is opened in another browser |
| `error` | why the setup network did not start; `""` otherwise (errors of a step are in `checklist`) |
| `network`, `network_address` | the network the device is on and its IPv4 address there, or `""` |
| `hostname`, `username` | for the `ssh` line at the end; `username` is `""` when no user was made |
| `closes_at` | Unix time when the setup closes by itself, `null` when it does not |
| `updated` | Unix time of this version of the file |

The file holds the code: any local user can read it. The code protects against people within radio range, not
against programs on the device. Passwords and keys are never in it, nor in the journal.

## Applications

The third step lists the applications the image knows, each with a tick box. The one of home-companion starts
ticked when the system is being installed; untick it for the system alone, which does not need any. On a device that has
a saved network and a login when the setup opens (another router, for instance) no box starts ticked. A ticked one is
installed in the last step, with its progress on the page and on the screen (a bar for the download; then what its
installer is doing, the last line it printed that begins with `==> `, and for how long it has been running), and it
takes the screen when it is ready (home-companion then asks for the language and Home Assistant there; the page goes on
to the end). If it fails, the reason is shown (the last line of its installer that begins with `ERROR:`, if there is
one) with "retry", "finish without it" and "change it", which goes back to this step. Later, `sudo
thinksmart-app-install install <id>` installs the latest stable release, also over a [release
candidate](#release-candidates), which can be newer: add `--prerelease` to stay with those. When the power goes in the
middle of an installation, it does not go on by itself at the next start: that command, or the setup [started
again](#starting-it-on-demand), does it from the beginning.

An application is a file `/etc/thinksmart-setup/apps.d/<id>.json`; the image has one, `home-companion.json`:

```json
{
  "name": "home-companion",
  "description": "Alfred, a voice assistant and smart display for Home Assistant.",
  "icon": "home-companion.jpg",
  "url": "https://github.com/m0s4ik/home-companion",
  "repo": "m0s4ik/home-companion",
  "asset": "home-companion-*-arm64.tar.gz",
  "sums": "SHA256SUMS",
  "run": ["./install.sh", "--yes"],
  "installed": "/opt/home-companion/VERSION"
}
```

`icon` (optional) is a file next to it, a PNG or JPEG of 64 KB at most, shown on the card (128×128 is enough); anything
else is not served. The card also shows the version and size of what would be installed when GitHub answers
(`thinksmart-app-install info`, kept for an hour).

`thinksmart-app-install` (root, started by the setup as `thinksmart-app-install.service`, outside the setup's
sandbox) takes the **latest stable release** of `repo` from GitHub over HTTPS, checks the one file named like `asset`
against its SHA-256 in the release's `sums` file, unpacks it under `/var/lib/thinksmart-setup/install`, where only root
writes (it must hold one directory), and runs `run` there as root, one application at a time. What it unpacked is
removed at the end; the installer's output goes to `/var/log/thinksmart-app-install-<id>.log`. The application counts
as installed when the file `installed` is there and is not empty. The checksum comes from the same release as the
bundle: it catches a broken download, not a taken-over repository. **An application listed in `apps.d` is trusted like
the image itself**; only root writes that directory, and the page can only choose among its ids, and whether to take
release candidates. Remove a file to stop offering it; add one to offer your own. `APPS_TICKED` in
`/etc/default/thinksmart-setup` (and in `config.env` when building; `none` there for an image with no box ticked) names
the ones whose box starts ticked.
`thinksmart-app-install list` shows them.

The same image can be installed with a box ticked: `image/tools/install.py --app home-companion` (the installer over
EDL, [flashing.md](flashing.md#in-one-command)) writes the ids into `/etc/thinksmart-setup/ticked` of the image file
before sending it. That file is 256 bytes: a marker line, by which the installer finds it inside the image, then one id
per line and line feeds to the end. Do not edit it by hand and do not change its size; without `--app` it stays empty,
and only `APPS_TICKED` counts.

### Release candidates

Under the applications there is "advanced", closed, with one box, not ticked: "also offer release candidates (versions
still being tested)". With it the setup takes the newest pre-release of `repo` if it is newer than the latest stable
release, and the stable release otherwise. Newer is by version (`v1.1.0` > `v1.1.0-rc10` > `v1.1.0-rc9` > `v1.0.1`), as in
home-companion's own updates; by the date of publication in a repository whose tags are not versions. The card then
shows the version that will be installed, and a line under the box says whether there is a candidate; when GitHub has
not told, the card shows no version. The box is for all the applications of the page. Drafts are never taken, and a
pre-release must have the same files as any release (one bundle, its checksum): one without them counts as if it were
not there, and the one before it is taken. If GitHub does not answer, the installation fails as it does without the box, with "retry";
it does not take the stable release instead without saying so.

By hand: `sudo thinksmart-app-install install <id> --prerelease`. The setup asks for the same with a line
`<id> prerelease` in `/var/lib/thinksmart-setup/apps.request` (one application in each line; `<id>` alone is the stable
release). `thinksmart-app-install info` says both:

```json
{"home-companion": {"version": "v1.0.0", "size": 132000000,
                    "prerelease": {"version": "v1.1.0-rc1", "size": 136000000}}}
```

`prerelease` is `null` when there is none newer than the stable release, and is not there when GitHub did not say.
`version` is `""` and `size` 0 for a repository that has only pre-releases.

### Adding an application

The list is open: a pull request that adds `<id>.json` (and an icon) to `image/rootfs/etc/thinksmart-setup/apps.d/`
puts another card on that step, and `--app <id>` then works for it with no other change. Because its installer runs
as root on every device that ticks it, an application is accepted only if

- its source is public under a free licence, and it is meant for this device;
- it publishes GitHub releases with one arm64 bundle and a checksum file, as in the example above;
- its installer can run unattended, says what it changes, and leaves the system's own files alone;
- it is not ticked by default: in the image of this repository `APPS_TICKED` names home-companion only.

The maintainers read the installer before merging and again when it changes much; a card can be removed.

Tried on one device: home-companion 0.5.0 installed from the box in the setup in about two and a half minutes. The
tests use made-up releases.

## Firewall

The device is on two networks during the setup, so the rules matter. The image's policy drops inbound traffic except
ssh and mDNS from the LAN. While the access point is up, and only then, the service adds two things, **before** the access
point starts, and removes them after it is gone (also after a crash):

- in the **chain `setup`** of `/etc/nftables.conf`, empty otherwise, that the input chain jumps to before its rules for
  the LAN (the default LAN ranges contain the access point's 10.42.0.0/24): from `ap0`, replies, DHCP (UDP 67), DNS (UDP/TCP
  53 to 10.42.0.1) and the page (TCP 80 to 10.42.0.1) are accepted, **everything else is dropped**: no ssh, no mDNS, no
  application port;
- a table of its own, **`inet thinksmart_setup`**, that drops whatever would be **forwarded** from or to `ap0`, neither to
  the home network nor to the internet. NetworkManager's shared mode turns IP forwarding on, masquerades the access point's
  clients and accepts them in a table of its own; in nftables an accept only ends its own chain, while a drop in any
  chain of the hook is final, so NetworkManager's rules cannot undo it. The same table drops packets for 10.42.0.1 that
  do not come from `ap0`: the page does not answer on the home network.

A reload of nftables removes both: the service notices within 10 s and starts the access point again. On an image whose
`nftables.conf` has no `setup` chain (before v0.6), the service adds the chain and puts the jump at the top of the input
chain at run time. If your home network itself is 10.42.0.0/24, the setup does not work (two networks with the same
addresses).

## Privileges

`thinksmart-setup run` is root for NetworkManager, `iw`, nftables, the console and the login account, under a systemd
sandbox (a limited set of capabilities; `/usr` and `/boot` read-only). The web server is a child process that binds port
80, then drops to `nobody` with no groups before it reads a single request; it asks the root process for everything
(status, code check, one of nine named actions) over a socket pair, and the root process checks the session and
validates every field before using it. The child reads by itself only the applications' icons. The separation is thin:
the state file with the code is world-readable (applications show it), so a flaw in the web child would still reach the
code. The page serves at most 32 connections at once, each for 30 s at most, and refuses headers of more than 4 KB; the
whole service gets 160 MB of memory (it uses 50 to 70) and 300 lines a minute in the journal. Python standard library
only.

## Threats

The setup network is **open**, because casdr found that this device's Wi-Fi firmware (QCA9379, `ath10k_sdio`)
cannot install WPA keys in access point mode. That is their finding, **not verified by us**. Within radio range,
while the setup runs:

- **Anyone can join the setup network** and see the page, but cannot do anything without the code. Guessing is slow:
  5 tries per code, then 30 s with no tries at all and a new code; on average about two months of continuous guessing, and with
  a saved network and a login the setup ends after 15 minutes. The same lockout lets someone in range **block the setup
  for as long as they keep sending wrong codes** (five every 30 s change the code each time), and so do keeping the
  page's 32 connections busy and taking all the addresses of the access point (a restart gives those back). Somebody
  near can keep you out, not get in.
- **Everything on the setup network travels in clear** (plain HTTP on an open network): someone recording the radio
  traffic learns **the Wi-Fi password the person types**, the code and the session cookie. The cookie is good only from
  the phone's address, but they can take that address, or enter the code too. They could make a user of their own with
  sudo (the user name shown at the end is worth a look), or
  send their own network before the person does. This is the real cost of an open setup network. Prefer a quiet
  moment, or change the password afterwards if this matters to you. A device that must never open a setup network by
  itself needs both the profile in the image (`WIFI_SSID`) and `OFFLINE_MINUTES=0` in `/etc/default/thinksmart-setup`:
  with the profile alone, ten minutes with the router off are enough to open one.
- **An impostor network** with the same name could show a copy of the page and collect the password; the real code
  is only on the device's screen, but a copy of the page does not need it to ask for a password.
- What a person with the code can do is limited to what the page offers: join a network, make a user with sudo
  (password or keys), have the device look up a GitHub name, set the host name and the time zone, have an application of
  `apps.d` installed, a release candidate too. The login password crosses the open setup network in clear like the
  Wi-Fi password does; keys (pasted or from GitHub) are public and do not matter. That is root access by design: whoever
  stands at the device and reads its screen owns it.

## Testing on a device

`image/tools/setup-device-test.sh root@<device> [minutes] --i-am-at-the-device`, from the build machine, by someone
next to the device with a phone or a computer, on a device that **has** a saved network. The device stays on its Wi-Fi
and the ssh connection should stay too. It installs nothing: the program runs from `/run` as a transient unit, and before
it starts, two transient timers are scheduled in systemd, independent of the program: after `minutes` (default 10) they
stop the test, remove the access point, `ap0` and the rules, and bring the saved connection back if it is gone; 5 minutes
later, if the Wi-Fi is still not connected, they reboot the device. The code is printed in the terminal before the access
point starts (the screen may belong to an application). What the last step does is real: skip the login and leave the
applications unticked to change nothing. An application is installed by the device's own `thinksmart-app-install`: that of
v0.6-rc2 or before answers "not an application of this image" when release candidates are asked for. The device needs `iw` and `dnsmasq` (package `dnsmasq-base`; images before v0.6 do not
have it).

## Open points

- The access point stays **open** (decided for v0.6: simplest for the person, and the code on the screen is the
  protection). WPA2 on it remains worth trying on a device (`802-11-wireless-security.key-mgmt wpa-psk` on the
  access point profile, the key shown in the QR code): if the firmware can do it, the password would no longer
  cross the air in clear.
- Access point and client on two different 2.4 GHz channels at once was not measured (only 2.4 GHz with 5 GHz).
