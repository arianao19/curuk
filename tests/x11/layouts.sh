#!/bin/sh
# The grid keeps its shape and the hotkey works on every keyboard layout.
#   xvfb-run -a -s '-screen 0 800x600x24' sh tests/x11/layouts.sh
# Needs xdotool, xev, setxkbmap and xkb-data. Keys are sent as keycodes (positions).
set -eu
runtime=$(mktemp -d)
export XDG_RUNTIME_DIR="$runtime" CURUK_BACKEND=x11 CURUK_LOG=debug
pid=
xev >/dev/null 2>&1 & keep=$! # Xvfb forgets the layout when its last client leaves
trap 'kill $keep $pid 2>/dev/null || true; rm -rf "$runtime"' EXIT
sleep 0.5
at() { xdotool getmouselocation | awk '{print $1, $2}' | tr -d 'xy:'; }
expect() {
  tries=0
  until test "$(at)" = "$2"; do
    tries=$((tries + 1))
    test $tries -lt 20 || { echo "$layout: $1 went to $(at), want $2" >&2; exit 1; }
    sleep 0.1
  done
}
opened() { grep -c 'grid opened' "$runtime/log" || true; }
for layout in us us:dvorak us:colemak fr de ru gr ara il; do
  case $layout in *:*) variant=${layout#*:} ;; *) variant= ;; esac
  # Device 5 is the XTEST keyboard xdotool types on.
  for device in 3 5; do setxkbmap -device $device -layout "${layout%:*}" -variant "$variant"; done
  sleep 0.3
  ./curuk >"$runtime/log" 2>&1 & pid=$!
  sleep 0.7
  if grep -q 'could not register' "$runtime/log"; then echo "$layout: hotkey not registered" >&2; exit 1; fi
  # keycode position cell centre: S, T, B, U on the 5x4 grid of 160x150 cells
  for step in '39 240 225' '28 720 75' '56 720 375' '30 240 525'; do
    ./curuk panel; sleep 0.2
    xdotool key "${step%% *}" 36
    expect "key ${step%% *}" "${step#* }"
  done
  ./curuk panel; sleep 0.2; xdotool key 38 47; expect 'position ;' '80 225'
  xdotool key Escape; sleep 0.1; xdotool mousemove 400 300
  ./curuk panel; sleep 0.2; xdotool key 60; expect 'position .' '80 225'
  # The hotkey: the key that prints ';', else its US position (47).
  code=$(xmodmap -pke | awk '$4 == "semicolon" { print $2; exit }')
  before=$(opened); xdotool keydown 64 key "${code:-47}" keyup 64; sleep 0.3
  test "$(opened)" -eq $((before + 1)) || { echo "$layout: hotkey did not open the grid" >&2; exit 1; }
  if [ -n "${SHOTS:-}" ]; then import -window root "$SHOTS/${layout%:*}$variant.png"; fi
  xdotool key Escape; ./curuk quit; wait $pid; pid=
  echo "ok $layout"
done
