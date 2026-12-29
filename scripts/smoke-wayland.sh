#!/bin/sh
# Wayland smoke: grid keys, in-grid scroll at the aimed point, and click.
set -eu
runtime=$(mktemp -d)
export XDG_RUNTIME_DIR="$runtime" WLR_BACKENDS=headless WLR_RENDERER=pixman WLR_LIBINPUT_NO_DEVICES=1
pid= fixture= wtype_pid=
cleanup() {
  for process in "$pid" "$fixture" "$wtype_pid"; do
    if [ -n "$process" ]; then kill "$process" 2>/dev/null || true; wait "$process" 2>/dev/null || true; fi
  done
  if [ -f "$runtime/curuk.log" ]; then grep -E 'ready|grid opened|motion_absolute|\.button\(|\.axis\(|pointer' "$runtime/curuk.log" | tail -30 || true; fi
  if [ -f "$runtime/compositor.log" ]; then tail -6 "$runtime/compositor.log"; fi
  rm -rf "$runtime"
}
trap cleanup EXIT
wait_for() {
  attempt=0
  until "$@"; do attempt=$((attempt + 1)); test "$attempt" -lt 45; sleep 0.1; done
}
socket() {
  for path in "$runtime"/wayland-*; do
    if test -S "$path"; then export WAYLAND_DISPLAY="${path##*/}"; return; fi
  done
  return 1
}
case "${1:-sway}" in
  sway)
    printf '%s\n' 'xwayland disable' >"$runtime/sway.conf"
    sway -c "$runtime/sway.conf" >"$runtime/compositor.log" 2>&1 &
    ;;
  labwc)
    unset DISPLAY WAYLAND_DISPLAY
    # Unbind the desktop: a click there would open a menu that takes the keys.
    printf '%s\n' '<labwc_config><mouse><context name="Root"><mousebind button="Left" action="Press"/></context></mouse></labwc_config>' >"$runtime/rc.xml"
    labwc -C "$runtime" >"$runtime/compositor.log" 2>&1 &
    ;;
  *)
    echo "usage: $0 [sway|labwc]" >&2
    exit 2
    ;;
esac
fixture=$!
wait_for socket
CURUK_BACKEND=wayland WAYLAND_DEBUG=1 CURUK_LOG=debug ./curuk >"$runtime/curuk.log" 2>&1 &
pid=$!
wait_for grep -q 'ready (Linux/Wayland)' "$runtime/curuk.log"
./curuk panel
wait_for grep -q 'grid opened' "$runtime/curuk.log"
# One wtype session, so the single virtual keyboard stays connected:
# q selects the top-left cell, Right moves the pointer, Page Down scrolls, Return clicks.
wtype -s 150 q -s 850 -k Right -s 100 -k Page_Down -s 850 -k Return &
wtype_pid=$!
sleep 0.35
if grep -q 'zwlr_virtual_pointer.*\.button(' "$runtime/curuk.log"; then echo 'button emitted before action' >&2; exit 1; fi
if grep -q 'zwlr_virtual_pointer.*motion_absolute' "$runtime/curuk.log"; then echo 'real pointer moved before action' >&2; exit 1; fi
if grep -q 'zwlr_virtual_pointer.*\.axis(' "$runtime/curuk.log"; then echo 'scroll emitted before action' >&2; exit 1; fi
wait_for grep -Eq 'zwlr_virtual_pointer.*\.axis\([0-9]+, 0, ([1-9][0-9]*|[0-9]*[1-9][0-9]*)\.[0-9]+' "$runtime/curuk.log"
if grep -q 'zwlr_virtual_pointer.*\.button(' "$runtime/curuk.log"; then echo 'click emitted by scroll' >&2; exit 1; fi
wait_for grep -q 'zwlr_virtual_pointer.*\.button(' "$runtime/curuk.log"
wait_for grep -q 'zwlr_virtual_pointer.*motion_absolute' "$runtime/curuk.log"
wait "$wtype_pid"
wtype_pid=
motion_line=$(grep -n 'zwlr_virtual_pointer.*motion_absolute' "$runtime/curuk.log" | tail -1 | cut -d: -f1)
button_line=$(grep -n 'zwlr_virtual_pointer.*\.button(' "$runtime/curuk.log" | head -1 | cut -d: -f1)
test "$button_line" -gt "$motion_line"
motion=$(grep 'zwlr_virtual_pointer.*motion_absolute' "$runtime/curuk.log" | tail -1 | sed -E 's/.*motion_absolute\([0-9]+, ([^,]+), ([^)]+)\).*/\1 \2/')
if grep -Eq 'configure.*1280x720' "$runtime/compositor.log"; then
  printf '%s\n' "$motion" | awk '$1 > 0 && $2 == 0 { ok = 1 } END { exit !ok }' || { echo 'motion not at nudged coordinate' >&2; exit 1; }
fi
# ';' clicks and keeps the grid, 3 Page Down scrolls three steps, '.' repeats and closes.
presses() { grep -Ec 'zwlr_virtual_pointer.*\.button\([0-9]+, 272, 1\)' "$runtime/curuk.log" || true; }
opens() { grep -c 'grid opened' "$runtime/curuk.log" || true; }
grew() { test "$(presses)" -ge "$1"; }
axis() { grep 'zwlr_virtual_pointer.*\.axis(' "$runtime/curuk.log" | tail -1 | sed -E 's/.*, ([-0-9.]+)\).*/\1/'; }
single=$(axis)
clicks=$(presses)
opened=$(opens)
./curuk panel
sleep 0.4
wtype -s 150 q -s 150 ';' -s 250 a -s 150 3 -s 50 -k Page_Down -s 150 ';' -s 250 -k Escape -s 150
wait_for grew $((clicks + 2))
test "$(presses)" -eq $((clicks + 2))
test "$(opens)" -eq $((opened + 1))
awk -v one="$single" -v three="$(axis)" 'BEGIN { exit !(one > 0 && three == 3 * one) }'
./curuk panel
sleep 0.4
wtype -s 150 . -s 150
wait_for grew $((clicks + 3))
test "$(presses)" -eq $((clicks + 3))
# A held key glides: one motion per frame, none after the release.
motions() { grep -c 'zwlr_virtual_pointer.*motion_absolute' "$runtime/curuk.log" || true; }
./curuk panel
sleep 0.4
before=$(motions)
wtype -s 150 -P l -s 700 -p l -s 300 -k Escape -s 150 &
wtype_pid=$!
sleep 1; during=$(motions); wait "$wtype_pid"; wtype_pid=
test $((during - before)) -gt 20 || { echo "glide sent $((during - before)) motions" >&2; exit 1; }
test "$(motions)" -eq "$during" || { echo 'glide went on after the release' >&2; exit 1; }
printf '%s\n' 'Verified Wayland grid, no pointer motion/axis/button before action, vertical scroll at aim, click, ; click-and-stay, counted scroll and . repeat'
./curuk quit
wait "$pid"
pid=
