#!/usr/bin/env bash
# package-deb.sh — build wup-thinserver_<version>_<arch>.deb.
#
# The package ships the staged /usr/local tree (daemon + GTK Settings app +
# session helpers), the systemd unit, an XDG autostart entry that runs the
# daemon inside the user's existing graphical session, and a postinst that
# only performs device-capability setup (KMS helper) and unit enablement.
# It NEVER creates accounts, NEVER sets passwords and NEVER pulls the
# headless desktop stack: Depends covers the app runtime plus the small
# session-helper set only (native-session.txt). The streamed-desktop
# packages (desktop.txt) are needed solely by the optional headless unit —
# see the postinst notice on non-graphical systems.
#
# Reuses the staged trees produced by package-native.sh / build-arm64.sh:
#   amd64 -> build-native-amd64/install-root
#   arm64 -> build-arm64/install-root
#
# Usage: scripts/package-deb.sh <amd64|arm64> [version] [outdir]
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
ARCH="${1:-amd64}"
VERSION="${2:-$(git -C "$ROOT" describe --tags --always 2>/dev/null || echo dev)}"
VERSION="${VERSION#v}"
OUTDIR="${3:-$ROOT/build/dist}"

case "$ARCH" in amd64|arm64) ;; *) echo "usage: $0 <amd64|arm64> [version] [outdir]" >&2; exit 2;; esac

log() { printf '\033[1;36m[package-deb]\033[0m %s\n' "$*"; }
die() { printf '\033[1;31m[package-deb] ERROR:\033[0m %s\n' "$*" >&2; exit 1; }

case "$ARCH" in
    amd64) STAGE="$ROOT/build-native-amd64/install-root" ;;
    arm64)
        if [ "$(uname -m)" = aarch64 ]; then
            STAGE="$ROOT/build-native-arm64/install-root"
        else
            STAGE="$ROOT/build-arm64/install-root"
        fi
        ;;
esac
[ -x "$STAGE/usr/local/bin/wup-thinserver" ] ||
    die "missing staged tree at $STAGE — run package-native.sh or build-arm64.sh first"

WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
PKGROOT="$WORK/pkg"
DEBIAN="$PKGROOT/DEBIAN"
mkdir -p "$DEBIAN" "$PKGROOT/usr/lib/systemd/system" \
         "$PKGROOT/usr/share/wup-thinserver"

# --- payload -----------------------------------------------------------------
cp -a "$STAGE/usr/local" "$PKGROOT/usr/"
install -m 644 "$ROOT/packaging/systemd/wup-thinserver.service" \
    "$PKGROOT/usr/lib/systemd/system/wup-thinserver.service"
install -D -m 644 "$ROOT/packaging/xdg/wup-thinserver.desktop" \
    "$PKGROOT/etc/xdg/autostart/wup-thinserver.desktop"
install -D -m 644 "$ROOT/packaging/xdg/wup-onboard.desktop" \
    "$PKGROOT/etc/xdg/autostart/wup-onboard.desktop"
install -D -m 644 "$ROOT/release/README.md" \
    "$PKGROOT/usr/share/doc/wup-thinserver/README.md"
install -D -m 644 "$ROOT/LICENSE" \
    "$PKGROOT/usr/share/doc/wup-thinserver/copyright"

# Depends: the app runtime plus the small graphical-session helper set.
# desktop.txt (Xvfb/XFCE/Firefox/VLC/...) is deliberately excluded — it is
# only needed by the optional headless appliance unit.
DEPS="$(cat "$ROOT/provisioning/packages/runtime.txt" \
    "$ROOT/provisioning/packages/native-session.txt" \
    | sed -e 's/#.*//' -e 's/^[[:space:]]*//' -e 's/[[:space:]]*$//' \
    | grep -v '^$' | sort -u \
    | sed 's/$/,/' | tr -d '\n' | sed 's/,$//; s/,/, /g')"
[ -n "$DEPS" ] || die "empty dependency list"

cat > "$DEBIAN/control" <<EOF
Package: wup-thinserver
Version: $VERSION
Section: net
Priority: optional
Architecture: $ARCH
Depends: $DEPS
Maintainer: WUP ThinServer <noreply@localhost>
Description: Streamed desktop for the Wii U GamePad
 WUP ThinServer streams a Linux desktop to the Wii U GamePad in H.264.
 On a desktop system it attaches to the user's existing graphical session
 (XDG autostart, X11 only). On a headless system the optional
 wup-thinserver.service unit runs a private Xvfb + XFCE desktop as the
 locked, unprivileged wup service account (install the desktop stack
 separately — it is not a dependency of this package).
EOF

cat > "$DEBIAN/postinst" <<'EOF'
#!/bin/sh
set -e
case "$1" in
    configure)
        # KMS capture helper: grant cap_sys_admin so the unprivileged
        # desktop user can export the DRM scanout as DMA-BUFs. Guarded:
        # only touch the exact packaged binary, only when it is
        # root-owned and not writable by group/other.
        KMS_HELPER=/usr/local/libexec/wupstreamd/wup-kms-helper
        if [ -f "$KMS_HELPER" ] && command -v setcap >/dev/null 2>&1; then
            own="$(stat -c '%U:%G' "$KMS_HELPER" 2>/dev/null || echo '')"
            # group/other write bits make file capabilities unsafe to grant
            wr="$(stat -c '%a' "$KMS_HELPER" 2>/dev/null | cut -c2-3)"
            case "$wr" in *[2367]*) wr=unsafe ;; *) wr=safe ;; esac
            if [ "$own" = "root:root" ] && [ "$wr" = safe ]; then
                setcap cap_sys_admin=ep "$KMS_HELPER" 2>/dev/null \
                    && echo "wup-thinserver: wup-kms-helper cap_sys_admin=ep" \
                    || echo "wup-thinserver: WARNING setcap failed on wup-kms-helper"
            else
                echo "wup-thinserver: WARNING $KMS_HELPER has unsafe ownership/mode ($own $(stat -c '%a' "$KMS_HELPER" 2>/dev/null)) — KMS capture disabled" >&2
            fi
        fi
        systemctl daemon-reload 2>/dev/null || true
        # Desktop installs (graphical.target, e.g. Raspberry Pi OS Desktop)
        # stream the user's own session via the XDG autostart entry — the
        # headless unit stays disabled. This package NEVER changes the
        # root password, NEVER grants sudo and NEVER sets any password;
        # the only account it may create is the locked `wup` service
        # account required by the headless unit (see below).
        if [ "$(systemctl get-default 2>/dev/null)" = "graphical.target" ]; then
            systemctl disable wup-thinserver.service 2>/dev/null || true
        elif command -v Xvfb >/dev/null 2>&1 && command -v xfce4-session >/dev/null 2>&1; then
            # Headless appliance: the unit runs as `wup`, a LOCKED service
            # account (no password, no sudo) created only if missing —
            # same policy as scripts/install-native.sh.
            if ! id wup >/dev/null 2>&1; then
                useradd -m -s /bin/bash wup
                mkdir -p /home/wup/.config/wup-thinserver
                cp /usr/local/share/wup-thinserver/settings.example.json \
                   /home/wup/.config/wup-thinserver/settings.json 2>/dev/null || true
                chown -R wup:wup /home/wup/.config/wup-thinserver
            fi
            mkdir -p /tmp/pulse-runtime /tmp/xdg-runtime
            chmod 700 /tmp/pulse-runtime /tmp/xdg-runtime
            chown wup:wup /tmp/pulse-runtime /tmp/xdg-runtime 2>/dev/null || true
            systemctl enable wup-thinserver.service 2>/dev/null || true
            if [ -d /run/systemd/system ]; then
                systemctl start wup-thinserver.service 2>/dev/null || true
            fi
        else
            echo "wup-thinserver: headless mode detected but the desktop" >&2
            echo "  stack (xvfb, xfce4-session, ...) is not installed." >&2
            echo "  Install it or use a graphical session; see" >&2
            echo "  /usr/share/doc/wup-thinserver/README.md" >&2
        fi
        ;;
esac
exit 0
EOF
chmod 0755 "$DEBIAN/postinst"

# prerm: stop the service before file removal on upgrade/purge.
cat > "$DEBIAN/prerm" <<'EOF'
#!/bin/sh
set -e
case "$1" in
    remove|deconfigure)
        systemctl stop wup-thinserver.service 2>/dev/null || true
        systemctl disable wup-thinserver.service 2>/dev/null || true
        ;;
esac
exit 0
EOF
chmod 0755 "$DEBIAN/prerm"

mkdir -p "$OUTDIR"
# arm64 packages target Raspberry Pi OS — mark them so they cannot be
# mistaken for a generic arm64 build.
PKGARCH="$ARCH"; [ "$ARCH" = arm64 ] && PKGARCH="arm64_rpi4"
DEB="$OUTDIR/wup-thinserver_${VERSION}_${PKGARCH}.deb"
rm -f "$DEB"
dpkg-deb --root-owner-group --build "$PKGROOT" "$DEB" >/dev/null
log "package: $DEB"
sha256sum "$DEB" > "$DEB.sha256"
cat "$DEB.sha256"
