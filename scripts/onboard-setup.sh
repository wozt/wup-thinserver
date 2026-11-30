#!/bin/sh
# onboard-setup: apply the ThinServer Onboard defaults.
#
# Runs inside the session (as wup, with DISPLAY + DBUS_SESSION_BUS_ADDRESS
# set) before Onboard starts. Product defaults are applied once per home
# volume (marker file); explicit ONBOARD_* environment overrides are
# applied on every start so they always win.
#
#   ONBOARD_DOCK_HEIGHT   docked keyboard height in px (default 190)
#   ONBOARD_LAYOUT        onboard layout name (e.g. a QWERTY/AZERTY variant)
set -eu

MARKER="$HOME/.config/wup-thinserver/.onboard-desktop-v1"
mkdir -p "$(dirname "$MARKER")"

gs() { gsettings set "$@" 2>/dev/null || true; }

# Docked keyboard height: explicit ONBOARD_DOCK_HEIGHT wins; otherwise scale
# with the primary output height (~26%, clamped) so the keyboard stays usable
# from 480p panels up to 4K. Falls back to 190 px when xrandr is unavailable.
dock_height() {
    if [ -n "${ONBOARD_DOCK_HEIGHT:-}" ]; then
        printf '%s\n' "$ONBOARD_DOCK_HEIGHT"; return
    fi
    screen_h="$(xrandr 2>/dev/null | awk '$1 ~ /^[0-9]+x[0-9]+/ && $2 ~ /\*/ { split($1, a, "x"); print a[2]; exit }')"
    case "$screen_h" in ''|*[!0-9]*) screen_h=720 ;; esac
    h=$(( screen_h * 26 / 100 ))
    [ "$h" -lt 140 ] && h=140
    [ "$h" -gt 340 ] && h=340
    printf '%s\n' "$h"
}

# --- one-time desktop defaults ----------------------------------------------
if [ ! -f "$MARKER" ]; then
    # Auto-appearance on editable fields (AT-SPI) + bottom docking.
    gs org.onboard.auto-show enabled true
    gs org.onboard.window docking-enabled true
    gs org.onboard.window docking-edge bottom
    gs org.onboard.window.landscape dock-height "$(dock_height)"
    gs org.onboard.start-minimized false
    # Hint GTK apps to expose accessibility (harmless where unsupported).
    gs org.gnome.desktop.interface toolkit-accessibility true
    touch "$MARKER"
    echo "[onboard-setup] desktop defaults applied"
fi

# --- per-start overrides ------------------------------------------------------
if [ -n "${ONBOARD_DOCK_HEIGHT:-}" ]; then
    gs org.onboard.window.landscape dock-height "$ONBOARD_DOCK_HEIGHT"
fi
if [ -n "${ONBOARD_LAYOUT:-}" ]; then
    gs org.onboard layout "$ONBOARD_LAYOUT"
fi

exit 0
