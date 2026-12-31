#!/bin/sh
# Grid opens on the cursor's monitor and Space moves it to the next. Needs a real Xorg
# with two side-by-side 1280x800 Xinerama heads (Xvfb does not expose RandR
# monitors through Xinerama). Recipe with the dummy driver, then from the repo
# root after `make`:
#   Xorg :5 -config dummy.conf &   # Virtual 2560 800, Modeline "2560x800"
#   export DISPLAY=:5
#   xrandr --output DUMMY0 --mode 2560x800
#   xrandr --setmonitor left 1280/338x800/211+0+0 DUMMY0
#   xrandr --setmonitor right 1280/338x800/211+1280+0 none
#   sh tests/x11/multimonitor.sh
set -eu
heads=$(xdpyinfo -ext XINERAMA | awk '/head #/{print $3, $5}' | paste -sd' ' -)
test "$heads" = "1280x800 0,0 1280x800 1280,0" || { echo "need two 1280x800 heads, got: $heads" >&2; exit 2; }
runtime=$(mktemp -d)
export XDG_RUNTIME_DIR="$runtime" CURUK_BACKEND=x11 CURUK_LOG=debug
pid= fixture=
cleanup() {
  for process in "$pid" "$fixture"; do
    if [ -n "$process" ]; then kill "$process" 2>/dev/null || true; wait "$process" 2>/dev/null || true; fi
  done
  rm -rf "$runtime"
}
trap cleanup EXIT
wait_for() {
  attempt=0
  until "$@"; do attempt=$((attempt + 1)); test "$attempt" -lt 45; sleep 0.1; done
}
# Window 400x300 at (1500,200) on the right head; cursor on the left head.
stdbuf -oL xev -name 'Curuk multimonitor fixture' -geometry 400x300+1500+200 -event mouse >"$runtime/mouse.log" 2>&1 &
fixture=$!
# Xvfb resets when its last client leaves and refuses whoever connects then, so
# xdotool waits until xev is in.
wait_for grep -q 'Outer window' "$runtime/mouse.log"
wait_for xdotool search --name '^Curuk multimonitor fixture$' >/dev/null
window=$(xdotool search --name '^Curuk multimonitor fixture$' | head -1)
xprop -id "$window" -f _NET_WM_PID 32c -set _NET_WM_PID "$fixture" >/dev/null
xprop -id "$window" -f WM_CLASS 8s -set WM_CLASS CurukFixture >/dev/null
xdotool windowfocus --sync "$window"
xdotool mousemove 100 100
./curuk >"$runtime/curuk.log" 2>&1 &
pid=$!
wait_for grep -q 'ready (Linux/X11)' "$runtime/curuk.log"
xdotool key alt+semicolon
wait_for grep -q 'grid opened' "$runtime/curuk.log"
# Space moves to the right head; s = its cell centred at (1664,300), inside the window.
xdotool key space
xdotool key s
sleep 0.2
xdotool key Return
wait_for grep -q 'ButtonRelease' "$runtime/mouse.log"
at=$(xdotool getmouselocation --shell | awk -F= '/^[XY]=/{print $2}' | paste -sd, -)
test "$at" = 1664,300 || { echo "clicked at $at, want 1664,300" >&2; exit 1; }
echo "Verified Space moves the grid to the next Xinerama head (click at $at)"
