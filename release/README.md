# WUP ThinServer — Installation

WUP ThinServer streams a Linux desktop to the Wii U GamePad ThinClient in
H.264/UDP. It runs either as a headless appliance (its own virtual XFCE
desktop) or attached to an existing graphical session.

Pick the artifact that matches your target:

| Artifact | Target | Contents |
|---|---|---|
| `wup-thinserver-<ver>-<arch>.zip` (`-arm64-rpi4` for arm64) | Debian 13-family PC | Native installer bundle |
| `wup-thinserver_<ver>_<arch>.deb` (`_arm64_rpi4` for arm64) | Debian 13 (amd64/arm64), incl. Raspberry Pi OS Desktop | APT package |
| `wup-thinserver-<ver>-<arch>.AppImage` (`-arm64-rpi4` for arm64) | Any Linux desktop | Settings app + daemon binaries |
| `docker-compose.yml` | Docker host | Container deployment (ghcr.io image) |

Every artifact ships `.sha256` files for local builds; GitHub releases
carry a single `SHA256SUMS` covering every asset. Verify with:

```sh
sha256sum -c SHA256SUMS
```

## Raspberry Pi OS Desktop (arm64)

The ARM64 `.deb` (suffixed `_arm64_rpi4`) is the supported path on a
Pi 4 running official **Raspberry Pi OS Desktop 64-bit**:

```sh
sudo apt install ./wup-thinserver_<ver>_arm64_rpi4.deb
```

1. Log in to the Pi desktop. **Choose the "Raspberry Pi X11" session** at
   the login screen — ThinServer requires X11 (see "X11 vs Wayland"
   below).
2. ThinServer autostarts in your session (`/etc/xdg/autostart/`) and
   streams *your* screen — wallpaper, panel and apps included.
3. Connect the GamePad (same Wi-Fi network); it appears in the connection
   menu.

The headless systemd unit (`wup-thinserver.service`) ships disabled on
desktop systems so it never competes with your session. The `.deb` does
not pull the virtual-desktop stack — for a headless appliance install use
the **zip bundle** instead (`sudo ./install.sh` on a `multi-user.target`
system installs Xvfb/XFCE and creates the locked `wup` service account).

### X11 vs Wayland

- **X11 session — supported.** The daemon captures the session's `DISPLAY`
  (X11 MIT-SHM / GetImage) or, with `capture_backend=3`, the DRM/KMS
  scanout through the bundled `wup-kms-helper` (installed with
  `cap_sys_admin=ep`).
- **Wayland session — NOT supported.** Raspberry Pi OS Bookworm/Trixie
  defaults to Wayland (labwc): there is no X11 root window to capture and
  XWayland only exposes X11 client windows, not the desktop. ThinServer
  does not pretend to support it — pick the X11 session at login.
- ThinServer never modifies the system's graphics or network
  configuration.

## Native Linux install (zip)

```sh
unzip wup-thinserver-<ver>-<arch>.zip
cd wup-thinserver-<ver>-<arch>
sudo ./install.sh                 # add --port N, --desktop WxH (headless)
```

Requires a Debian 13 (trixie) systemd system on amd64 or arm64 with
network access. The installer never changes the root password and never
creates passworded or sudo-capable accounts; it picks the run mode from
`systemctl get-default`:

- **`graphical.target`** (desktop): installs only the runtime libraries
  plus small session helpers, adds the XDG autostart entry — the daemon
  streams the user's existing X11 session (see above). No extra account.
- **`multi-user.target`** (headless): installs the streamed-desktop stack
  (Xvfb + XFCE + PulseAudio + Onboard + Firefox ESR) and enables
  `wup-thinserver.service` as the locked, unprivileged `wup` service
  account (no password, no sudo), started at boot.

## Debian package (.deb)

```sh
sudo apt install ./wup-thinserver_<ver>_<arch>.deb
```

Depends covers the application runtime plus the small session-helper set
(`onboard`, `pactl`, `xrandr`, codecs, `libcap2-bin` for the KMS helper) —
it does **not** pull the XFCE/Xvfb/Firefox desktop stack. The postinst
only grants `cap_sys_admin` on the KMS helper (with ownership/mode
checks) and applies the same graphical-vs-headless logic as the zip
installer: on `graphical.target` the unit stays disabled and the XDG
autostart entry streams the session; on headless systems the unit is
enabled only when the desktop stack is already installed (install it
separately, or use the zip installer which pulls it via APT).
Same options afterwards: `systemctl edit wup-thinserver` for drop-in
overrides.

## AppImage

```sh
chmod +x wup-thinserver-<ver>-<arch>.AppImage
./wup-thinserver-<ver>-<arch>.AppImage          # GTK Settings app
./wup-thinserver-<ver>-<arch>.AppImage daemon   # streaming daemon
```

The AppImage carries the Settings app and daemon binaries only — run it
inside an existing X11 session (`DISPLAY` must be set); the full
Xvfb/XFCE session still requires a system install (deb/zip/native).

## Docker

```sh
docker login ghcr.io            # if the package is private
docker compose up -d            # pulls ghcr.io/wozt/wup-thinserver:<tag>
```

The shipped `docker-compose.yml` is the merged base + GamePad overlay:
it runs the appliance in host network mode (required by the GamePad
discovery protocol) and passes `/dev/uinput` so the daemon can create
the virtual "WUP ThinServer Gamepad" controller. If the host has no
`/dev/uinput`, delete the `devices:` and `device_cgroup_rules:` blocks —
desktop mode works without them.

Optional camera overlay (v4l2loopback "Wii U GamePad Camera"):

```sh
docker compose -f docker-compose.yml -f docker-compose.camera.yml up -d
```

See `docs/` in the repository for the full configuration reference.

## Verifying downloads

GitHub releases include one `SHA256SUMS` file covering every asset:

```sh
sha256sum -c SHA256SUMS
```
