# Installation & deployment

Deployment profiles sharing the same daemon and session helpers:

| Profile | Method | Status |
|---|---|---|
| AMD64/ARM64 Docker | `docker compose up -d` | primary |
| Debian-family native (.deb / zip) | `apt install` / `scripts/install-native.sh` | supported |
| Raspberry Pi OS Desktop (arm64 .deb) | `apt install` + X11 session | supported |

## Docker (primary)

### Build and run

```sh
docker compose up -d --build     # first build takes a while (desktop + x264)
docker compose ps
docker compose logs -f wup-thinserver
```

### Common commands

```sh
docker compose stop              # stop container (session processes end)
docker compose start             # start again
docker compose restart           # restart
docker compose down              # stop and remove container (volume kept)
docker compose up -d --build     # rebuild after pulling changes
docker compose logs -f           # logs
docker compose exec --user wup wup-thinserver bash   # shell as the desktop user
```

The entrypoint starts as root only to provision the `wup` account, then drops
to `wup` via `setpriv` — the session itself is never root. `docker compose
exec` defaults to root; use `--user wup` (or `docker exec -u wup`) for a
desktop-user shell, `-u root` for administration.

### Hostname, account and password

- The container hostname defaults to **`wup-thinserver`** (`hostname` inside,
  terminal prompt `wup@wup-thinserver:~$`). Override with `THIN_HOSTNAME` in
  `.env`. The host machine's hostname is untouched.
- The desktop user is **`wup`** with home `/home/wup` (persistent volume).
- Baseline appliance accounts: **`wup`/`wup`** (member of `sudo`) and
  **`root`/`wup`**. This applies to every deployment — Docker and native
  installs — so a fresh device is console-accessible out of the box.
  Override per deployment with `WUP_PASSWORD` / `WUP_PASSWORD_HASH` /
  `WUP_ROOT_PASSWORD` / `WUP_SUDO=0`.

Change the password (pick one):

```sh
# a) one-shot env (not persisted across `down`; use .env to persist)
#    .env:  WUP_PASSWORD=...   or   WUP_PASSWORD_HASH=$(openssl passwd -6 '...')
docker compose up -d

# b) after the container runs (interactive, never logged):
docker exec -it -u root wup-thinserver wup-set-password

# c) password hash without a TTY:
docker exec -u root wup-thinserver usermod -p '$(openssl passwd -6 SECRET)' wup
```

Optional in-container sudo (does **not** affect the host; the container is
the isolation boundary):

```sh
# .env: WUP_SUDO=0            -> keep wup out of the sudo group
#      WUP_SUDO_NOPASSWD=1    -> passwordless sudo inside the container only
docker compose up -d
```

### GamePad (virtual controller) mode

Desktop mode needs nothing extra. For Gamepad mode — the native virtual
evdev controller that games and RetroArch-style emulators can use — add
the optional overlay on hosts with `/dev/uinput` (kernel `uinput` module):

```sh
docker compose -f docker-compose.yml -f docker-compose.gamepad.yml up -d --build
```

What the overlay does (`docker-compose.gamepad.yml` documents each part):

- bind-mounts `/dev/uinput` (no `privileged`, no host `/dev/input`);
- lets the entrypoint `mknod` a private `/dev/uinput-wup` node so the
  host's own uinput permissions are untouched;
- starts `wup-gamepad-devd`, a small watcher that creates
  `/dev/input/eventN` for `WUP ThinServer Gamepad` so SDL/evdev apps can
  open it, and removes stale nodes after mode switches;
- adds `libsdl2-2.0-0` to the image so SDL applications can enumerate the
  controller.

What it does **not** do — read before relying on it:

- The virtual controller is created in the **shared host kernel**: SDL and
  evdev applications running on the host itself can also see
  `WUP ThinServer Gamepad`. Docker isolates the device *nodes* visible
  inside the container; it does not virtualize the kernel input
  subsystem. There is no complete input-device isolation.
- Physical host keyboards, mice and controllers are **not** mounted into
  the container; only the single virtual node is reachable.
- Hosts without uinput keep working: Desktop mode is unaffected and
  Gamepad mode reports the probe error in Settings. Set `WUP_GAMEPAD=0`
  to disable the overlay even when `/dev/uinput` is present, or point
  `WUP_UINPUT_PATH` at a differently named node.

Switch modes live from the GamePad (HOME+X) or in Settings — the choice
is persisted and applies without a restart.

### GamePad camera (optional virtual webcam)

Camera capture is off by default and does not require a Docker device when
only the embedded Settings preview is used. To expose the camera as a virtual
webcam, create one dedicated host v4l2loopback node with the exact identity
ThinServer validates:

```sh
sudo modprobe v4l2loopback video_nr=42 \
  card_label="Wii U GamePad Camera" exclusive_caps=1
v4l2-ctl --device=/dev/video42 --all | grep 'Card type'
```

Then add the camera overlay:

```sh
docker compose -f docker-compose.yml -f docker-compose.camera.yml up -d --build
```

The overlay exposes only the selected node as `/dev/video42-host`. The root
provisioning phase creates a private `/dev/video42` node with the same device
numbers for the unprivileged `wup` account, then drops privileges. It does not
use `privileged`, mount the whole host `/dev`, or change host-node ownership.
Set `WUP_CAMERA_DEVICE=/dev/videoN` when the dedicated host node has another
number. The Gamepad and camera overlays can be combined by passing all three
Compose files. An unrelated webcam is rejected even if it is accidentally
mapped because its V4L2 card label will not match `Wii U GamePad Camera`.

For a native install, load the same loopback module and grant the account
ThinServer runs as write access through the host's normal `video`
group/device policy. Preview alone needs no loopback module.

### Installing extra packages

```sh
docker exec -u root wup-thinserver apt-get update
docker exec -u root wup-thinserver apt-get install -y <pkg>
```

- Survives `docker compose restart` / `stop`+`start` (container filesystem
  is kept).
- **Lost on `docker compose down` + `up`** (container recreated). For
  permanent additions either add the package to `docker/Dockerfile` (and
  rebuild) or commit a derived image — runtime `apt` installs are not part
  of the persistent `wup-home` volume.

### Configuration migration

On every start the entrypoint runs idempotent migrations against the
persistent home volume — no `down -v` needed for software updates:

- `wup-migrate-settings` rewrites `~/.config/wup-thinserver/settings.json`
  to the current schema (desktop controller bindings, Onboard command) and
  keeps a `.pre-desktop-migration.bak` backup.
- `onboard-setup` applies the docked/auto-show Onboard defaults once
  (marker file); `ONBOARD_*` env vars override on every start.
- `wup-install-desktop-shortcut` adds WUP ThinServer Settings to the localized
  XDG desktop when absent, marks it executable/trusted, and never overwrites a
  customized launcher.
- Documents, Firefox profiles, downloads and unrelated XFCE settings are
  never touched.

### Persistent data

The GamePad user's home (`/home/wup`) is a named volume `wup-home`:
Firefox profiles, bookmarks, downloads, XFCE settings, Onboard settings and
the daemon's `settings.json` survive container recreation.

```sh
# backup
docker run --rm -v wup-thinserver_wup-home:/data -v "$PWD":/backup \
    alpine tar czf /backup/wup-home-$(date +%F).tgz -C /data .

# reset the desktop environment (keeps the image)
docker compose down
docker volume rm wup-thinserver_wup-home
docker compose up -d

# uninstall
docker compose down -v          # also deletes the home volume
docker rmi wup-thinserver:latest
```

### Networking

The container uses bridge networking (default compose network). The daemon
needs:

- UDP **50001** broadcast listener (pad discovery, bound on the container's
  interfaces) — GamePad beacons reach it because the GamePad broadcasts.
- UDP replies to the GamePad's source port (ephemeral host port → pad :50000).

Outbound UDP to the LAN works through NAT; inbound discovery relies on the
GamePad's broadcast `B` packets, which Docker's bridge forwards only if the
container shares the host network **or** the pad's subnet broadcast reaches
the bridge. For the first prototype `network_mode: host` is used — see
`docker-compose.yml` comments for the rationale and how to switch to bridge
with `macvlan`/`ipvlan` later.

> Port conflicts: WUP ThinServer and the original WUP Stream server both
> listen on UDP 50001 for discovery and send to pad :50000. They can coexist
> (each binds its own ephemeral socket; `SO_REUSEPORT`/`SO_REUSEADDR` is set
> on the discovery socket), but a pad pairs with whichever server answers —
> do not run both against the same GamePad.

### Inspecting the virtual display (testing without a GamePad)

```sh
docker compose exec wup bash
DISPLAY=:99 xwd -root -silent | xwdtopnm | pnmtopng > /tmp/screen.png   # needs x11-apps/netpbm
# or simpler, inside the image:
DISPLAY=:99 import -window root /tmp/screen.png                        # imagemagick (optional)
ffmpeg -f x11grab -video_size 1280x720 -i :99 -frames:v 1 /tmp/shot.png
```

`x11vnc` can be added for interactive debugging (not installed by default).

## Native installation (Debian 13 family, amd64/arm64)

Two artifacts, same installer:

- **`.deb`** — `sudo apt install ./wup-thinserver_<ver>_<arch>.deb`
- **zip bundle** — `unzip` then `sudo ./install.sh`
  (`scripts/package-native.sh` / `scripts/install-native.sh --prebuilt`)

`scripts/install-native.sh` performs an idempotent native install. It is a
plain application install: **it never changes the root password and never
creates or modifies user accounts with passwords or sudo.**

- installs `wup-thinserver`, `wup-thinserver-settings`,
  `wup-thin-entrypoint` and helper scripts into `/usr/local`,
- installs the runtime libraries plus a small session-helper set
  (`provisioning/packages/runtime.txt` + `native-session.txt`),
- grants `cap_sys_admin=ep` on `wup-kms-helper` (guarded: only when the
  binary is root-owned and not group/other-writable),
- sets up the run mode described below,
- never touches the host user's existing desktop, session or X settings.

The headless streamed-desktop stack (`desktop.txt`: Xvfb, XFCE, Firefox,
VLC, ...) is installed **only** for headless appliance installs — never
on a Desktop system.

### Two run modes (auto-detected)

The installer picks the mode from `systemctl get-default`:

**Desktop mode — `graphical.target`** (e.g. Raspberry Pi OS Desktop,
regular Debian desktop):

- `/etc/xdg/autostart/wup-thinserver.desktop` is installed: at login the
  daemon starts **inside the user's graphical session** and streams *that*
  screen — the session's own apps, panel, wallpaper. No Xvfb, no XFCE
  stack, no second desktop, no extra account.
- The daemon reads `~/.config/wup-thinserver/settings.json` of the
  *logged-in user*; defaults apply when absent. Configure with
  `wup-thinserver-settings` (applications menu) or by editing the file.
- The capture backends are the same as everywhere: X11 MIT-SHM /
  GetImage, KMS CPU, KMS EGL (`capture_backend` in settings).

**Headless mode — `multi-user.target`** (server, VM, appliance):

- The streamed-desktop stack is installed and `wup-thinserver.service`
  is enabled at boot: Xvfb + XFCE + PulseAudio null sink + Onboard + the
  streaming daemon. No monitor or login manager required.
- The session runs as `wup`, a **locked service account** created only
  if missing: no password (cannot log in), no sudo membership. It exists
  purely so systemd has an unprivileged uid to run the desktop as.

```sh
sudo ./install.sh                 # or: sudo apt install ./wup-thinserver_*.deb
sudo ./install.sh --help          # all options (--desktop, --port, ...)
sudo ./install.sh --uninstall     # remove (keeps /home/wup unless --remove-user)
```

Tunables: desktop resolution (`DESKTOP_WIDTH`/`DESKTOP_HEIGHT`, headless
mode), listening port/address, keyboard layout, locale, optional virtual
gamepad, persistent settings path. See docs/CONFIGURATION.md.

### Raspberry Pi OS Desktop (arm64)

The ARM64 `.deb` installs on Raspberry Pi OS Desktop 64-bit the same way:

```sh
sudo apt install ./wup-thinserver_<ver>_arm64_rpi4.deb
```

Then **log in with an X11 session**: at the login screen choose the
session named "Raspberry Pi X11" (Pi OS Bookworm/Trixie defaults to a
Wayland session — labwc — which ThinServer does **not** support).

**X11 vs Wayland — read this:**

- ThinServer captures an X11 display (`DISPLAY`) or the DRM/KMS scanout.
  On Wayland there is no X11 root window to grab: XWayland only exposes
  the X11 *client* windows, not the desktop, panel or wallpaper, so
  streaming would show a broken/partial image.
- On the X11 session everything works: desktop attach via autostart, and
  for better performance `capture_backend=3` (KMS EGL on the vc4/V3D GPU)
  can be enabled in settings — the KMS helper is installed with
  `cap_sys_admin=ep` by the package (`libcap2-bin` is a declared
  dependency).
- Do **not** let ThinServer modify the system's graphics or network
  configuration — it doesn't. The optional KMS session kit
  (`wup-xorg.service`, `xorg.conf.headless`, `wup-display-mode`, fallback
  EDID) is installed under `/usr/local/share/wup-thinserver/kms-session/`
  and is only used when you opt into `WUP_SESSION=kms` yourself; on a
  normal desktop session it is never touched.

## Security notes

- No authentication or encryption: anyone on the LAN who can reach the
  daemon's UDP ports can view the desktop and inject input. **Trusted
  networks only.**
- The container is unprivileged (`USER wup`), no `--privileged`, no host
  Docker socket, no host X11 (`/tmp/.X11-unix`) or PulseAudio socket mounts.
- Firefox keeps its sandbox and security features; the container adds no
  `--no-sandbox` flags.
- Input injection uses XTest into the session display only.
- `/dev/uinput` virtual-gamepad mode is optional and off by default
  (`input.mode = 1`, kb/mouse). If enabled it needs `uinput` group access.
