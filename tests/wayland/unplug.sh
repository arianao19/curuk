#!/bin/sh
# Monitors of different sizes come and go on headless Sway; the grid and the
# pointer must follow the ones that are left. Needs a CURUK_WITH_WAYLAND=1
# build, sway and wtype. Usage: sh tests/wayland/unplug.sh (from repo root)
# Sway 1.10 keeps a dangling focus when an output goes away under a layer surface
# (no more keyboard focus, or a crash), so nothing is typed after the last step.
set -u
runtime=$(mktemp -d)
export XDG_RUNTIME_DIR="$runtime" WLR_BACKENDS=headless WLR_RENDERER=pixman WLR_LIBINPUT_NO_DEVICES=1
cat >"$runtime/sway.conf" <<'CONF'
xwayland disable
output HEADLESS-1 resolution 1920x1080 position 0 0
output HEADLESS-2 resolution 1280x720 position 1920 0
output HEADLESS-3 resolution 3840x2160 scale 1.5 position 1920 0
CONF
sway -c "$runtime/sway.conf" >"$runtime/sway.log" 2>&1 &
sway=$!
curuk= fail=0
trap 'kill $curuk $sway 2>/dev/null; wait 2>/dev/null; rm -rf "$runtime"' EXIT
i=0
until ls "$runtime" | grep -q '^wayland-[0-9]$'; do i=$((i + 1)); [ $i -lt 50 ] || break; sleep 0.1; done
sleep 0.3
WAYLAND_DISPLAY=$(ls "$runtime" | grep '^wayland-[0-9]$' | head -1)
SWAYSOCK=$(ls "$runtime"/sway-ipc*)
export WAYLAND_DISPLAY SWAYSOCK
swaymsg -q create_output
sleep 0.5
CURUK_BACKEND=wayland WAYLAND_DEBUG=1 ./curuk >"$runtime/curuk.log" 2>&1 &
curuk=$!
sleep 1

# Choose the top left cell and click; the last two numbers are the output size.
check() {
  from=$(($(wc -l <"$runtime/curuk.log") + 1))
  ./curuk panel
  sleep 0.6
  wtype -s 150 q -k Return
  sleep 0.5
  got=$(tail -n +"$from" "$runtime/curuk.log" | grep -ao 'motion_absolute([0-9, ]*)' | tail -1 |
    sed 's/motion_absolute([0-9]*, //; s/)//')
  if [ "$got" = "$2" ] && kill -0 $sway 2>/dev/null; then echo "ok   $1: $got"
  else echo "FAIL $1: got '$got', want '$2'"; fail=1; fi
}
check 'two monitors' '128, 90, 1280, 720'
swaymsg -q output HEADLESS-2 unplug
sleep 0.5
from=$(($(wc -l <"$runtime/curuk.log") + 1))
./curuk scroll 0 3
sleep 0.2
if tail -n +"$from" "$runtime/curuk.log" | grep -aq 'axis('; then echo 'ok   scroll right after the unplug'
else echo 'FAIL scroll right after the unplug sent nothing'; fail=1; fi
check 'the small one unplugged' '192, 135, 1920, 1080'
swaymsg -q create_output
sleep 0.5
./curuk move 2000 100
check 'a 4K one at scale 1.5 plugged in' '256, 180, 2560, 1440'
./curuk panel
sleep 0.5
swaymsg -q output HEADLESS-3 unplug
sleep 0.5
if kill -0 $curuk 2>/dev/null; then echo 'ok   it is unplugged under the open grid'
else echo 'FAIL curuk died with the monitor'; fail=1; fi
exit $fail
