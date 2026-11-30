#!/bin/sh
# onboard-session: launch Onboard inside a native graphical session.
#
# Installed as an XDG autostart companion to wup-thinserver.desktop, this
# reproduces the Docker entrypoint behaviour on a Desktop install:
# apply the ThinServer Onboard defaults once, start Onboard hidden, and
# let AT-SPI auto-show + the GamePad X toggle (onboard-toggle) bring the
# keyboard back. Exits quietly when Onboard or a session bus is missing.
set -u

ONBOARD_BIN="${ONBOARD_BIN:-onboard}"
SETUP_BIN="${ONBOARD_SETUP:-onboard-setup}"

command -v "$ONBOARD_BIN" >/dev/null 2>&1 || exit 0

# Desktop defaults (auto-show, docking, layout) — marker-guarded inside.
if command -v "$SETUP_BIN" >/dev/null 2>&1; then
    "$SETUP_BIN" >/dev/null 2>&1 || true
fi

# Never run a second instance (another autostart path or a manual launch).
pgrep -x "${ONBOARD_BIN##*/}" >/dev/null 2>&1 && exit 0

"$ONBOARD_BIN" >/dev/null 2>&1 &

# Hide it again so it does not pop up at login; auto-show on editable
# fields and the GamePad X button bring it back (same as entrypoint.sh).
sleep 2
if command -v gdbus >/dev/null 2>&1; then
    gdbus call --session --dest org.onboard.Onboard \
        --object-path /org/onboard/Onboard/Keyboard \
        --method org.onboard.Onboard.Keyboard.Hide >/dev/null 2>&1 || true
fi
exit 0
