#!/usr/bin/env bash
# install-native.sh — idempotent native installer for WUP ThinServer.
#
# Supports Debian 13 on amd64 and arm64. ThinServer is installed as a
# regular Linux application: the daemon, the GTK Settings app and the
# session helpers land in /usr/local via meson (or a staged --prebuilt
# tree). It NEVER changes the root password and NEVER modifies existing
# accounts.
#
# Two run modes, picked automatically from the system default target:
#
#   graphical.target (Desktop installs, e.g. Raspberry Pi OS Desktop)
#       Installs only the runtime libraries plus the small session-helper
#       set (native-session.txt: onboard, pactl, xrandr, ...). An XDG
#       autostart entry runs the daemon inside the user's own graphical
#       session (X11 only — see docs/INSTALLATION.md for Wayland) and it
#       streams THAT screen. No extra user, no systemd appliance, no
#       desktop stack is installed.
#
#   multi-user.target (headless installs)
#       Installs the streamed-desktop stack (desktop.txt: Xvfb + XFCE +
#       PulseAudio null sink + Onboard + Firefox ESR) and enables
#       wup-thinserver.service, which runs the private desktop as the
#       unprivileged `wup` account. That account is created LOCKED (no
#       password, no sudo) — it exists only so systemd has a uid to run
#       the session as; it is not a login account.
#
# Usage:
#   sudo scripts/install-native.sh [options]
#   sudo scripts/install-native.sh --uninstall
#
# Options:
#   --desktop WxH       virtual display resolution, headless mode
#                       (default 1280x720)
#   --keyboard LAYOUT   X11 keyboard layout, headless mode (default us)
#   --port N            UDP listen port for the daemon (headless mode;
#                       default: keep config)
#   --hostname NAME     set the system hostname (explicit opt-in only)
#   --prebuilt DIR      install from a staged usr/local tree instead of
#                       compiling (used by the zip bundle)
#   --skip-packages     packages are already installed; valid only
#                       together with --prebuilt
#   --no-start          install everything but do not enable/start the unit
#                       (headless mode only)
#   --uninstall         remove the installation (keeps /home/wup by default)
#   --remove-user       with --uninstall: also delete the wup account
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
PKGDIR="$ROOT/provisioning/packages"
UNIT_SRC="$ROOT/packaging/systemd/wup-thinserver.service"
UNIT_DST=/etc/systemd/system/wup-thinserver.service
DROPIN_DIR=/etc/systemd/system/wup-thinserver.service.d
DROPIN="$DROPIN_DIR/10-wup.conf"
AUTOSTART_DST=/etc/xdg/autostart/wup-thinserver.desktop
AUTOSTART_KBD_DST=/etc/xdg/autostart/wup-onboard.desktop
WUP_USER=wup
WUP_HOME=/home/$WUP_USER
WUP_CONFIG_DIR="$WUP_HOME/.config/wup-thinserver"
WUP_CONFIG="$WUP_CONFIG_DIR/settings.json"

DESKTOP="1280x720"; KEYBOARD="us"; PORT=""; HOSTNAME=""
PREBUILT=""; SKIP_PACKAGES=0; NO_START=0; UNINSTALL=0; REMOVE_USER=0
while [ $# -gt 0 ]; do case "$1" in
    --desktop) DESKTOP="$2"; shift 2;;
    --keyboard) KEYBOARD="$2"; shift 2;;
    --port) PORT="$2"; shift 2;;
    --hostname) HOSTNAME="$2"; shift 2;;
    --prebuilt) PREBUILT="$2"; shift 2;;
    --skip-packages) SKIP_PACKAGES=1; shift;;
    --no-start) NO_START=1; shift;;
    --uninstall) UNINSTALL=1; shift;;
    --remove-user) REMOVE_USER=1; shift;;
    -h|--help) sed -n '2,55p' "$0"; exit 0;;
    *) echo "unknown option $1" >&2; exit 2;;
esac; done

log() { printf '\033[1;36m[install-native]\033[0m %s\n' "$*"; }
die() { printf '\033[1;31m[install-native] ERROR:\033[0m %s\n' "$*" >&2; exit 1; }

[ "$(id -u)" = 0 ] || die "must run as root"
[ "$SKIP_PACKAGES" = 0 ] || [ -n "$PREBUILT" ] ||
    die "--skip-packages requires --prebuilt"
[ -r /etc/os-release ] || die "not a systemd/Debian system"
. /etc/os-release
[ "${ID:-}" = "debian" ] || log "warning: not Debian ($ID) — package lists may differ"
ARCH="$(dpkg --print-architecture 2>/dev/null || uname -m)"
case "$ARCH" in amd64|arm64) ;; *) die "unsupported architecture: $ARCH";; esac

GRAPHICAL=0
[ "$(systemctl get-default 2>/dev/null)" = "graphical.target" ] && GRAPHICAL=1

pkgs() { sed -e 's/#.*//' -e 's/^[[:space:]]*//' -e 's/[[:space:]]*$//' "$1" | grep -v '^$'; }

# ---------- uninstall ---------------------------------------------------------
if [ "$UNINSTALL" = 1 ]; then
    systemctl disable --now wup-thinserver.service 2>/dev/null || true
    rm -f "$UNIT_DST" "$AUTOSTART_DST" "$AUTOSTART_KBD_DST"; rm -rf "$DROPIN_DIR"
    systemctl daemon-reload 2>/dev/null || true
    if [ -d "$ROOT/build" ] && command -v meson >/dev/null; then
        meson uninstall -C "$ROOT/build" 2>/dev/null || true
    else
        for f in wup-thinserver wup-thinserver-settings wup-thin-entrypoint \
                 onboard-toggle onboard-setup onboard-session \
                 wup-install-desktop-shortcut \
                 wup-migrate-settings wup-set-password wup-gamepad-devd; do
            rm -f "/usr/local/bin/$f"
        done
        rm -rf /usr/local/share/wup-thinserver
        rm -f /usr/local/share/applications/wup-thinserver-settings.desktop \
              /usr/local/share/icons/hicolor/scalable/apps/wup-thinserver-settings.svg
    fi
    if [ "$REMOVE_USER" = 1 ]; then
        userdel -r "$WUP_USER" 2>/dev/null || die "could not remove $WUP_USER"
        log "removed user $WUP_USER"
    elif [ -d "$WUP_HOME" ]; then
        log "kept $WUP_USER and $WUP_HOME"
    fi
    log "uninstalled (package removal is left to the administrator)"
    exit 0
fi

# ---------- packages ------------------------------------------------------------
# Graphical installs get the app runtime + the small session-helper set.
# The streamed-desktop stack (Xvfb/XFCE/Firefox/VLC/...) is reserved for
# headless appliance installs and is never pulled onto a Desktop system.
if [ "$SKIP_PACKAGES" = 1 ]; then
    log "using packages resolved by the bundle (arch: $ARCH)"
else
    log "installing packages (arch: $ARCH, mode: $([ "$GRAPHICAL" = 1 ] && echo desktop || echo headless))"
    export DEBIAN_FRONTEND=noninteractive
    apt-get update -qq
    if [ "$GRAPHICAL" = 1 ]; then
        apt-get install -y -qq $(pkgs "$PKGDIR/runtime.txt") \
            $(pkgs "$PKGDIR/native-session.txt")
    else
        apt-get install -y -qq $(pkgs "$PKGDIR/runtime.txt") \
            $(pkgs "$PKGDIR/desktop.txt")
    fi
    if [ -z "$PREBUILT" ]; then
        apt-get install -y -qq $(pkgs "$PKGDIR/build.txt")
    fi
fi
command -v meson >/dev/null || [ -n "$PREBUILT" ] || die "meson missing after package install"

# ---------- account (headless appliance only) ------------------------------------
# The headless unit needs a uid to run the private desktop as. The account
# is created with NO password (locked for login) and NO sudo: it is a
# service identity, not a user account. Desktop installs never create it.
if [ "$GRAPHICAL" = 0 ] && ! id "$WUP_USER" >/dev/null 2>&1; then
    useradd -m -s /bin/bash "$WUP_USER"
    log "created locked service account $WUP_USER ($WUP_HOME)"
elif [ "$GRAPHICAL" = 0 ]; then
    log "user $WUP_USER already exists"
fi
if [ "$GRAPHICAL" = 0 ]; then
    mkdir -p "$WUP_CONFIG_DIR"
    # .config itself must belong to the desktop user: xfconfd/xfce4-session
    # run as that user and fail silently (black screen, no WM/panel) when
    # the directory is root-owned. Only the directory itself is chowned,
    # not its whole content.
    chown "$WUP_USER:$WUP_USER" "$WUP_HOME/.config"
    chown -R "$WUP_USER:$WUP_USER" "$WUP_CONFIG_DIR"
    mkdir -p /tmp/pulse-runtime /tmp/xdg-runtime
    chmod 700 /tmp/pulse-runtime /tmp/xdg-runtime
    chown "$WUP_USER:$WUP_USER" /tmp/pulse-runtime /tmp/xdg-runtime
fi

# ---------- build / install ---------------------------------------------------------
if [ -n "$PREBUILT" ]; then
    [ -d "$PREBUILT/usr/local" ] || die "prebuilt dir lacks usr/local: $PREBUILT"
    cp -a "$PREBUILT/usr/local/." /usr/local/
    log "installed prebuilt tree from $PREBUILT"
else
    cd "$ROOT"
    if [ ! -d build ] || [ "${WUP_REBUILD:-0}" = 1 ]; then
        rm -rf build
        meson setup build --buildtype=release -Dsettings_app=enabled
    fi
    meson compile -C build -j"$(nproc)"
    meson install -C build
    log "built and installed to /usr/local"
fi

# ---------- KMS capture helper ---------------------------------------------------------
# wup-kms-helper exports the DRM scanout as DMA-BUFs for capture_backend 2/3.
# It runs as the desktop user, so it needs cap_sys_admin to read framebuffers
# it does not own. setcap lives in libcap2-bin (runtime.txt dependency).
KMS_HELPER=/usr/local/libexec/wupstreamd/wup-kms-helper
if [ -f "$KMS_HELPER" ] && command -v setcap >/dev/null 2>&1; then
    setcap cap_sys_admin=ep "$KMS_HELPER" \
        && log "wup-kms-helper: cap_sys_admin=ep" \
        || log "warning: setcap failed on wup-kms-helper"
fi

# ---------- daemon settings (headless appliance only) ----------------------------------
# On desktop installs the daemon uses the invoking user's own
# ~/.config/wup-thinserver/settings.json and creates it with defaults on
# first run — nothing to provision here.
if [ "$GRAPHICAL" = 0 ] && [ ! -f "$WUP_CONFIG" ]; then
    cp /usr/local/share/wup-thinserver/settings.example.json "$WUP_CONFIG"
    chown "$WUP_USER:$WUP_USER" "$WUP_CONFIG"
fi
if [ "$GRAPHICAL" = 0 ] && [ -n "$PORT" ]; then
    python3 - "$WUP_CONFIG" "$PORT" <<'PY'
import json, sys
path, port = sys.argv[1], int(sys.argv[2])
cfg = json.load(open(path))
cfg["listen_port"] = port
json.dump(cfg, open(path, "w"), indent=2)
PY
    chown "$WUP_USER:$WUP_USER" "$WUP_CONFIG"
    log "settings updated (listen_port=$PORT)"
fi

# ---------- systemd / session autostart --------------------------------------------------
if [ "$GRAPHICAL" = 1 ]; then
    # Stream the user's own session: XDG autostart entry, X11 only. The
    # headless unit stays on disk but disabled — it cannot run anyway
    # without the desktop.txt stack, which graphical installs skip.
    install -D -m 644 "$ROOT/packaging/xdg/wup-thinserver.desktop" \
        "$AUTOSTART_DST"
    # Onboard companion entry: same session-attach behaviour as the Docker
    # entrypoint (setup defaults, hidden start, X-button toggle).
    install -D -m 644 "$ROOT/packaging/xdg/wup-onboard.desktop" \
        "$AUTOSTART_KBD_DST"
    systemctl disable --now wup-thinserver.service 2>/dev/null || true
    rm -f "$UNIT_DST"; rm -rf "$DROPIN_DIR"
    systemctl daemon-reload 2>/dev/null || true
    log "desktop session detected: autostart entry installed (X11 session required)"
else
    install -m 644 "$UNIT_SRC" "$UNIT_DST"
    mkdir -p "$DROPIN_DIR"
    {
        echo "# managed by scripts/install-native.sh — do not edit"
        echo "[Service]"
        echo "Environment=DESKTOP_WIDTH=${DESKTOP%x*}"
        echo "Environment=DESKTOP_HEIGHT=${DESKTOP#*x}"
        echo "Environment=KEYBOARD_LAYOUT=${KEYBOARD}"
        echo "Environment=WUP_THIN_CONFIG=${WUP_CONFIG}"
    } > "$DROPIN"
    chmod 644 "$DROPIN"
    if [ "$NO_START" = 0 ]; then
        systemctl daemon-reload
        systemctl enable --now wup-thinserver.service
        log "wup-thinserver.service enabled and started"
    else
        # Offline/chroot installs have no running systemd manager. `enable`
        # only creates the wanted symlink and is therefore safe offline;
        # daemon-reload and start belong to the first real boot.
        systemctl enable wup-thinserver.service
        log "wup-thinserver.service enabled (not started: --no-start)"
    fi
fi

# ---------- hostname (explicit opt-in only) ----------------------------------------------
if [ -n "$HOSTNAME" ]; then
    hostnamectl set-hostname "$HOSTNAME" 2>/dev/null || hostname "$HOSTNAME"
    log "hostname set to $HOSTNAME"
fi

if [ "$GRAPHICAL" = 1 ]; then
    log "done. ThinServer will stream the graphical session at next login (X11 session required)."
else
    log "done. The streamed desktop starts at boot on display :99 (virtual)."
fi
log "Admin: systemctl status wup-thinserver.service ; journalctl -u wup-thinserver -f"
