# Roadmap

Status terms: **planned**, **in progress**, **implemented**,
**automatically tested**, **validated on physical hardware**, and
**known limitation** are intentionally distinct.

1. **Baseline — implemented / automatically tested.** Audit independent
   server and GamePad-client builds, Docker health, protocol pins, and NetFS
   deployment. Physical usability retest remains open.
2. **Live configuration — implemented / automatically tested.** Protected
   local IPC, validation, atomic persistence, input-state release, and live
   snapshot publication.
3. **Integrated settings application — in progress.** The real GTK editor,
   live monitor, icon, menu entry, and persistent-home desktop migration are
   implemented. Host-side Desktop/Gamepad switching, evdev mapping and SDL
   detection are automatically tested; Docker device integration and the
   HOME+X client shortcut remain in progress. Profiles, detailed gesture
   controls, seven JSON themes, and JSON localization remain planned. Docker
   runtime validation passes for Desktop mode.
3b. **GamePad camera uplink — implemented / automatically tested.** ThinClient
   sends bounded V2 H.264 fragments; ThinServer shares one background decoder
   between independent Announce and Preview consumers, validates the exact
   dedicated V4L2 identity, exposes a protected embedded preview, and ships an
   optional non-privileged Docker device overlay. Physical camera validation
   and Docker runtime evidence remain pending.
4. **PC protocol client — planned.** Independent C11/Meson repository,
   discovery/handshake, exact packet reassembly, and GamePad-targeted H.264
   reconstruction feasibility before SDL presentation claims.
5. **SDL client and automated laboratory — planned.** Video/audio, viewport
   touch mapping, Xbox controller, headless scenarios, screenshots, measured
   diagnostics, and deterministic fault injection.
6. **Native Debian-family installation — done.** `provisioning/` shares
   package lists and the session entrypoint between Docker and native;
   `scripts/install-native.sh` installs the daemon, settings app and
   `wup-thinserver.service` for the unprivileged `wup` user. On
   `graphical.target` systems an XDG autostart entry streams the user's
   existing X11 session instead of the headless Xvfb appliance.
7. **Release artifacts — done.** Incremental CI publishes native
   zip/.deb/AppImage for amd64 and arm64 plus the multi-arch Docker image
   and compose bundle. Custom OS images (Pi rpi-image-gen/pi-gen, QEMU
   appliance) were removed in favor of official OS images + `.deb`.
8. **Raspberry Pi OS Desktop (arm64) — next.** Flash official Raspberry Pi
   OS Desktop 64-bit, `apt install` the arm64 `.deb`, log in with the X11
   session, connect the GamePad. KMS EGL capture (`capture_backend=3`) is
   the performance path to validate on the physical board.
9. **Performance and hardware encoding — planned.** Measure first; enable no
   hardware encoder until proven compatible with the physical GamePad.
