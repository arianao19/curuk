#!/bin/sh
# The keyboard is taken only while the grid is open, and always given back.
#   xvfb-run -a -s '-screen 0 800x600x24' sh tests/x11/keyboard.sh
# Needs cc, libX11, xdotool and xev.
set -eu
runtime=$(mktemp -d)
export XDG_RUNTIME_DIR="$runtime" CURUK_BACKEND=x11 CURUK_LOG=debug
log="$runtime/log" pid= window= holder=
trap 'kill $pid $window $holder 2>/dev/null || true; rm -rf "$runtime"' EXIT
fail() { echo "keyboard: $1" >&2; cat "$log" >&2; exit 1; }
wait_for() { n=0; until "$@"; do n=$((n + 1)); test $n -lt 50 || fail "no $*"; sleep 0.1; done; }
opened() { grep -c 'grid opened' "$log" || true; }
launch() { ./curuk "$@" >"$log" 2>&1 & pid=$!; wait_for grep -q 'ready (Linux/X11)' "$log"; }
finish() { ./curuk quit; wait $pid; pid=; }
shown() { xwininfo -root -tree | awk '/ 800x600\+0\+0 /{print $1}' | grep 0x |
  while read -r id; do xwininfo -id "$id"; done | grep -q IsViewable; }
keys() { grep -A2 "^$1 " "$runtime/keys" | sed -n 's/.*keysym 0x[0-9a-f]*, \([A-Za-z]*\)).*/\1/p' | tr '\n' ' '; }

cat >"$runtime/hold.c" <<'C'
#include <X11/Xlib.h>
#include <stdlib.h>
#include <unistd.h>
int main(int c, char **v) {
    Display *d = XOpenDisplay(0);
    int bad = !d || XGrabKeyboard(d, DefaultRootWindow(d), 0, 1, 1, 0);
    if (!bad) { XSync(d, 0); write(1, "held\n", 5); usleep(atoi(v[c - 1]) * 1000); }
    return bad;
}
C
${CC:-cc} -o "$runtime/hold" "$runtime/hold.c" ${X11_FLAGS:-} -lX11

stdbuf -oL xev -geometry 300x200+0+0 -event keyboard >>"$runtime/keys" 2>&1 & window=$!
# Xvfb resets when its last client leaves and refuses whoever connects then, so
# xdotool waits until xev is in.
wait_for grep -q 'Outer window' "$runtime/keys"
wait_for xdotool search --name '^Event Tester$' >/dev/null
xdotool windowfocus "$(xdotool search --name '^Event Tester$' | head -1)"; sleep 0.2

# A misspelt modifier must not turn the bare letter into the hotkey.
printf '[keybindings]\nopen = "hyper+g"\n' >"$runtime/typo.toml"
launch --config "$runtime/typo.toml"
xdotool key g; sleep 0.3
test "$(opened)" = 0 || fail 'hyper+g took the g key'
test "$(keys KeyPress)" = 'g ' || fail 'g did not reach the window'
finish
launch
: >"$runtime/keys"

# Held for a moment, as by the window manager shortcut that ran the command: open.
"$runtime/hold" 300 >/dev/null & holder=$!
sleep 0.1; ./curuk panel; test "$(opened)" = 0 || fail 'opened too early'; wait_for grep -q 'grid opened' "$log"
wait $holder; wait_for shown
xdotool key Escape; sleep 0.2; if shown; then fail 'Esc did not close the grid'; fi
# Held for good: no grid that ignores every key.
"$runtime/hold" 2500 >/dev/null & holder=$!
sleep 0.1; ./curuk panel; wait_for grep -q 'XGrabKeyboard failed' "$log"
if shown; then fail 'a grid without the keyboard stayed open'; fi
wait $holder

# A held Esc closes the grid and does not repeat into the window.
: >"$runtime/keys"
./curuk panel; wait_for shown
xdotool keydown Escape; sleep 1.2; xdotool keyup Escape; sleep 0.2
test -z "$(keys KeyPress)" || fail "leaked: $(keys KeyPress)"
xdotool key x; sleep 0.2
test "$(keys KeyPress)" = 'x ' || fail "after Esc the window got: $(keys KeyPress)"
# A key typed before Esc is up belongs to the window.
./curuk panel; wait_for shown
xdotool keydown Escape; sleep 0.1; xdotool key a; xdotool keyup Escape; xdotool key b; sleep 0.2
test "$(keys KeyPress)" = 'x a b ' || fail "rollover gave: $(keys KeyPress)"

# A held movement key glides, stops on release, and a tap is one pixel.
at() { xdotool getmouselocation --shell | sed -n 's/^X=//p'; }
xdotool mousemove 100 300; ./curuk panel; wait_for shown
xdotool key l; sleep 0.3; test "$(at)" = 101 || fail "tap moved to $(at)"
xdotool keydown l; sleep 0.5; a=$(at); sleep 0.3; b=$(at); xdotool keyup l; sleep 0.1; c=$(at); sleep 0.3
test "$a" -gt 105 && test $((b - a)) -gt $((a - 102)) || fail "glide went 102, $a, $b"
test "$(at)" = "$c" || fail 'the glide went on after the release'
xdotool keydown h; sleep 2.2; test "$(at)" = 0 || fail "the edge is at $(at)"
xdotool key Escape; xdotool keyup h; sleep 0.2
if shown; then fail 'Esc during a glide did not close the grid'; fi
finish
echo 'Verified the keyboard is taken only while the grid is open, and gliding'
