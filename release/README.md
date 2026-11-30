# WUP ThinServer — Installation

WUP ThinServer streams a Linux desktop to the Wii U GamePad ThinClient in
H.264/UDP. It runs either as a headless appliance (its own virtual XFCE
desktop) or attached to an existing graphical session.

Pick the artifact that matches your target:

| Artifact | Target | Contents |
|---|---|---|
| `wup-thinserver-<ver>-<arch>.zip` | Debian 13-family PC | Native installer bundle |
| `wup-thinserver_<ver>_<arch>.deb` | Debian 13 (amd64/arm64), incl. Raspberry Pi OS Desktop | APT package |
| `wup-thinserver-<ver>-<arch>.AppImage` | Any Linux desktop | Settings app + daemon binaries |
| `docker-compose.yml` | Docker host | Container deployment (ghcr.io image) |

Every artifact ships `.sha256` files for local builds; GitHub releases
carry a single `SHA256SUMS` covering every asset. Verify with:

```sh
sha256sum -c SHA256SUMS
```

## Raspberry Pi OS Desktop (arm64)

The ARM64 `.deb` is the supported path on a Pi 4 (or any arm64 board)
running official **Raspberry Pi OS Desktop 64-bit**:

```sh
sudo apt install ./wup-thinserver_<ver>_arm64.deb
```

1. Log in to the Pi desktop. **Choose the "Raspberry Pi X11" session** at
   the login screen — ThinServer requires X11 (see "X11 vs Wayland"
   below).
2. ThinServer autostarts in your session (`/etc/xdg/autostart/`) and
   streams *your* screen — wallpaper, panel and apps included.
3. Connect the GamePad (same Wi-Fi network); it appears in the connection
   menu.

The headless systemd unit (`wup-thinserver.service`) is installed but
**disabled** on desktop systems so it never competes with your session.
To run the virtual-desktop appliance instead, enable it manually:
`sudo systemctl enable --now wup-thinserver.service` and remove the
autostart file (`/etc/xdg/autostart/wup-thinserver.desktop`).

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
sudo ./install.sh                 # add --password, --port N, --desktop WxH
```

Requires a Debian 13 (trixie) systemd system on amd64 or arm64 with
network access; the installer pulls the desktop session packages via APT,
creates the `wup` account and picks the run mode from
`systemctl get-default`:

- **`graphical.target`** (desktop): installs the XDG autostart entry —
  the daemon streams the user's existing X11 session (see above).
- **`multi-user.target`** (headless): enables `wup-thinserver.service` —
  Xvfb + XFCE + PulseAudio null sink + Onboard + the daemon as the
  unprivileged `wup` user, started at boot.

## Debian package (.deb)

```sh
sudo apt install ./wup-thinserver_<ver>_<arch>.deb
```

APT resolves the full dependency set (XFCE session, PulseAudio, Onboard,
Firefox ESR, codecs, `libcap2-bin` for the KMS helper). The postinst
creates the `wup`/`wup` account, writes the baseline settings file and
applies the same graphical-vs-headless logic as the zip installer.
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
