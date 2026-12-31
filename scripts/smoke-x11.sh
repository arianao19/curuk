#!/bin/sh
# X11 smoke: grid keys, in-grid Shift+h/j/k/l scroll at the aimed point, and click.
set -eu
runtime=$(mktemp -d)
export XDG_RUNTIME_DIR="$runtime" CURUK_BACKEND=x11 CURUK_LOG=debug
pid= fixture=
cleanup() {
  for process in "$pid" "$fixture"; do
    if [ -n "$process" ]; then kill "$process" 2>/dev/null || true; wait "$process" 2>/dev/null || true; fi
  done
  if [ -f "$runtime/curuk.log" ]; then tail -25 "$runtime/curuk.log"; fi
  if [ -f "$runtime/mouse.log" ]; then tail -25 "$runtime/mouse.log"; fi
  rm -rf "$runtime"
}
trap cleanup EXIT
wait_for() {
  attempt=0
  until "$@"; do attempt=$((attempt + 1)); test "$attempt" -lt 45; sleep 0.1; done
}
coords() { xdotool getmouselocation --shell | awk -F= '/^[XY]=/{print $2}' | paste -sd, -; }
stdbuf -oL xev -name 'Curuk review fixture' -geometry 300x220+100+80 -event mouse -event keyboard >"$runtime/mouse.log" 2>&1 &
fixture=$!
# Xvfb resets when its last client leaves and refuses whoever connects then, so
# xdotool waits until xev is in.
wait_for grep -q 'Outer window' "$runtime/mouse.log"
wait_for xdotool search --name '^Curuk review fixture$' >/dev/null
window=$(xdotool search --name '^Curuk review fixture$' | head -1)
xprop -id "$window" -f _NET_WM_PID 32c -set _NET_WM_PID "$fixture" >/dev/null
xprop -id "$window" -f WM_CLASS 8s -set WM_CLASS CurukFixture >/dev/null
xdotool windowfocus --sync "$window"
xdotool mousemove 180 160
sleep 0.3
# The focused fixture receives a printable key before curuk activates.
xdotool key a
wait_for grep -q 'keysym 0x61, a' "$runtime/mouse.log"
keys_before=$(grep -c 'keysym 0x61, a' "$runtime/mouse.log")
# Started twice at once, exactly one becomes the daemon.
./curuk >"$runtime/curuk.log" 2>&1 &
pid=$!
./curuk >"$runtime/second.log" 2>&1 &
second=$!
wait_for grep -q 'ready (Linux/X11)' "$runtime/curuk.log" "$runtime/second.log"
sleep 0.5
if grep -q 'ready (Linux/X11)' "$runtime/second.log"; then
  kill "$pid" 2>/dev/null || true
  if grep -q 'ready (Linux/X11)' "$runtime/curuk.log"; then kill "$second"; echo 'two daemons are running' >&2; exit 1; fi
  pid=$second
  mv "$runtime/second.log" "$runtime/curuk.log"
else
  kill "$second" 2>/dev/null || true # its settings window in a GTK build
fi
# Without a command socket nothing could stop or even see the daemon: refuse.
if XDG_RUNTIME_DIR="$runtime/missing" timeout 3 ./curuk 2>/dev/null; then status=0; else status=$?; fi
if [ "$status" != 1 ]; then echo "no socket: exit $status, want 1" >&2; exit 1; fi
# A typo is reported, not sent.
if ./curuk lefft_click 2>/dev/null || ./curuk --bogus panel 2>/dev/null; then echo 'bad command accepted' >&2; exit 1; fi
# With the daemon running and idle, typing still reaches the focused fixture.
keys_before=$(grep -c 'keysym 0x61, a' "$runtime/mouse.log" || true)
xdotool windowfocus --sync "$window"
xdotool key a
daemon_typing() {
  count=$(grep -c 'keysym 0x61, a' "$runtime/mouse.log" || true)
  test "$count" -gt "$keys_before"
}
wait_for daemon_typing
keys_before=$(grep -c 'keysym 0x61, a' "$runtime/mouse.log" || true)
xdotool key alt+semicolon
wait_for grep -q 'grid opened' "$runtime/curuk.log"
opened=$(grep -c 'grid opened' "$runtime/curuk.log" || true)
# s selects the 800x600 display cell centred at 240,225, inside the fixture; the cursor does not move yet.
xdotool key s
sleep 0.2
test "$(coords)" = 180,160
if grep -q 'ButtonPress' "$runtime/mouse.log"; then echo 'button emitted before action' >&2; exit 1; fi
# Shift+j scrolls down at the aim (Button5 = wheel down), no click, and the
# application must not see the Shift.
xdotool keydown shift key j keyup shift
wait_for grep -q 'button 5,' "$runtime/mouse.log"
if grep 'button 5,' "$runtime/mouse.log" | grep -q 'state 0x1,'; then echo 'Shift leaked into scroll' >&2; exit 1; fi
if grep -q 'button 1' "$runtime/mouse.log"; then echo 'click emitted by scroll' >&2; exit 1; fi
# Return clicks the current aim (Button1) and closes the grid.
xdotool key Return
wait_for grep -q 'button 1,' "$runtime/mouse.log"
test "$(coords)" != 180,160
# Escape after reopening returns keyboard input to the focused fixture.
xdotool windowfocus --sync "$window"
xdotool key alt+semicolon
reopened() {
  count=$(grep -c 'grid opened' "$runtime/curuk.log" || true)
  test "$count" -ge $((opened + 1))
}
wait_for reopened
xdotool key Escape
sleep 0.2
test "$(grep -c 'grid opened' "$runtime/curuk.log" || true)" -ge $((opened + 1))
xdotool key a
key_after() {
  count=$(grep -c 'keysym 0x61, a' "$runtime/mouse.log" || true)
  test "$count" -gt "$keys_before"
}
wait_for key_after
# Events are checked against a lines-at-start snapshot so older actions never
# satisfy a later wait. xev prints ButtonPress/ButtonRelease on one line, then
# "state 0x..., button N," on the next, so a press or release starts a segment.
snap() {
  wc -l <"$runtime/mouse.log" | awk '{print $1 + 1}'
}
log_since() {
  tail -n +"$1" "$runtime/mouse.log"
}
# wait_events KIND BUTTON COUNT
# KIND right: 1 ButtonPress + 1 ButtonRelease, exact.
# KIND double: 2 ButtonPress + 2 ButtonRelease, exact.
# KIND drag: 1 ButtonPress + 1 ButtonRelease, exact, with MotionNotify between.
wait_events() {
  ended=
  until log_since "$start" | awk -v want="$1" -v btn="$2" -v need="$3" '
    $1 == "ButtonPress" { kind=1; next }
    $1 == "ButtonRelease" { kind=2; next }
    $1=="MotionNotify" && held { motion=1 }
    kind && /button [0-9]+,/ { if (index($0, "button " btn ",") > 0) { if(kind==1) {presses++; held=1} else { releases++; held=0 } } kind=0 }
    END { exit !(presses == need && releases == need && (want != "drag" || motion)) }
  '; do
    ended=$((ended + 1))
    test "$ended" -lt 45 || { echo "timed out waiting for $1: $3x button $2" >&2; exit 1; }
    sleep 0.1
  done
}
# open_grid: a fresh grid must raise the cumulative opened count every time.
opened=$(grep -c 'grid opened' "$runtime/curuk.log" || true)
open_grid() {
  opened=$((opened + 1))
  xdotool windowfocus --sync "$window"
  xdotool key alt+semicolon
  opened_at_least() {
    count=$(grep -c 'grid opened' "$runtime/curuk.log" || true)
    test "$count" -ge "$opened"
  }
  wait_for opened_at_least
}
no_pointer_before() {
  if log_since "$start" | grep -q 'ButtonPress'; then
    echo "pointer event before $1" >&2; exit 1
  fi
}
# Right click: s m emits one Button3 press and one release, then closes.
open_grid
start=$(snap)
xdotool key s
xdotool key m
wait_events right 3 1
# Double click: s y emits two Button1 presses and two releases.
open_grid
start=$(snap)
xdotool key s
xdotool key y
wait_events double 1 2
# Drag: s anchors the start, Tab resets the grid to pick the drop, s picks it,
# Return emits one Button1 press, a motion, and one release.
open_grid
start=$(snap)
xdotool key s
xdotool key Tab
xdotool key s
no_pointer_before 'Tab drag drop'
xdotool key Return
wait_events drag 1 1
# '.' repeats that drag from a fresh grid without a letter.
open_grid
start=$(snap)
xdotool key period
wait_events drag 1 1
# ';' clicks and keeps the grid: two clicks, one open, then a counted scroll.
open_grid
start=$(snap)
xdotool key s semicolon s semicolon
wait_events stay 1 2
start=$(snap)
xdotool key s 3 Next Escape
wait_events count 5 9
# A held hotkey opens once, and held again closes once without reopening.
sleep 0.2
opened=$((opened + 1))
hold() { xdotool keydown alt keydown semicolon; sleep 1.2; xdotool keyup semicolon keyup alt; sleep 0.2; }
hold
test "$(grep -c 'grid opened' "$runtime/curuk.log")" -eq "$opened"
start=$(snap)
xdotool key s semicolon
wait_events held 1 1
hold
test "$(grep -c 'grid opened' "$runtime/curuk.log")" -eq "$opened"
keys_before=$(grep -c 'keysym 0x61, a' "$runtime/mouse.log" || true)
xdotool key a
wait_for key_after
printf 'Verified X11 grid, scroll Button5 at aim, Return click Button1 at %s, m Button3 press/release, y double Button1, Tab drag Button1 press/move/release, . repeat, ; click-and-stay, counted scroll, held hotkey, and keyboard focus returned after Escape\n' "$(coords)"
./curuk quit
wait "$pid"
pid=
