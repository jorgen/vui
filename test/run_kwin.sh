#!/usr/bin/env bash
# Runs the drag that needs a real compositor (G111) inside a KWin of its own: a virtual output, its
# own runtime directory, D-Bus session and configuration, so nothing of a desktop session is
# touched. The pointer and the keyboard are KWin's fake input, which a private instance gives to
# any client.
#
#   test/run_kwin.sh build/vui_tests
#
# Arguments after the binary go to it in place of the choice of that one test. With
# VUI_WAYLAND_TOPLEVEL_DRAG=0 the drag runs as on a compositor without xdg_toplevel_drag_v1, where
# no window is carried. KWIN_LOG=<file> keeps what KWin wrote.
set -euo pipefail
binary=$(realpath "$1")
shift
if [ $# -eq 0 ]; then set -- '-tc=wayland: a real local drag*'; fi
dir=$(mktemp -d)
trap 'rm -rf "$dir"' EXIT
mkdir -p "$dir/run" "$dir/config" "$dir/cache" "$dir/data" "$dir/state"
chmod 700 "$dir/run"
export XDG_RUNTIME_DIR="$dir/run" XDG_CONFIG_HOME="$dir/config" XDG_CACHE_HOME="$dir/cache" XDG_DATA_HOME="$dir/data" XDG_STATE_HOME="$dir/state"
unset WAYLAND_DISPLAY WAYLAND_SOCKET DISPLAY XAUTHORITY
export KWIN_WAYLAND_NO_PERMISSION_CHECKS=1
cat >"$dir/session" <<EOF
#!/usr/bin/env bash
VUI_REAL_LOCAL_DRAG=1 VUI_BACKEND=wayland "$binary"$(printf ' %q' "$@") >"$dir/output" 2>&1
echo \$? >"$dir/status"
EOF
chmod +x "$dir/session"
timeout 300 dbus-run-session -- kwin_wayland --virtual --width 1280 --height 800 --socket vui-kwin --no-lockscreen --no-global-shortcuts --exit-with-session "$dir/session" >"$dir/kwin.log" 2>&1 || true
if [ -n "${KWIN_LOG:-}" ]; then cp "$dir/kwin.log" "$KWIN_LOG"; fi
cat "$dir/output" 2>/dev/null || cat "$dir/kwin.log"
exit "$(cat "$dir/status" 2>/dev/null || echo 1)"
