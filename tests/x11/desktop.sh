#!/bin/sh
# Desktop shell on X11 with a mock panel and notification daemon: tray item,
# dbusmenu, settings window, reload, notifications, launcher and autostart.
# Needs a CURUK_WITH_GTK=1 build, Xvfb, xdotool, gdbus, python3-gi:
#   make TARGET_OS=Linux CURUK_WITH_GTK=1
#   dbus-run-session -- sh tests/x11/desktop.sh ./curuk
set -u
bin=$(cd "$(dirname "$1")" && pwd)/$(basename "$1")
here=$(cd "$(dirname "$0")" && pwd)
t=$(mktemp -d "${TMPDIR:-/tmp}/curuk-desktop.XXXXXX")
export HOME="$t/home" XDG_CONFIG_HOME="$t/home/.config" XDG_DATA_HOME="$t/home/.local/share" XDG_RUNTIME_DIR="$t/run"
mkdir -p "$HOME" "$XDG_RUNTIME_DIR" && chmod 700 "$XDG_RUNTIME_DIR"
cfg="$XDG_CONFIG_HOME/curuk/curuk.toml"
mkdir -p "$(dirname "$cfg")"
printf '[keybindings]\nopen = "ctrl+alt+g" # grid\n\n[general]\nscroll_step = 3\n' > "$cfg"
pass=0 fail=0
ok() { if eval "$2"; then pass=$((pass + 1)); echo "PASS $1"; else fail=$((fail + 1)); echo "FAIL $1"; fi; }
wait_for() { i=0; while ! eval "$1"; do i=$((i + 1)); [ $i -lt 50 ] || return 1; sleep 0.1; done; }
win() { xdotool search --name '^Curuk Settings$' 2>/dev/null | head -1; }
item() { sed -n 's/^register \([^ ]*\) from.*/\1/p' "$t/mock.log" | tail -1; }
menu() { gdbus call --session -d "$(item)" -o /MenuBar -m com.canonical.dbusmenu.Event "$1" clicked '<0>' 0 >/dev/null; }
cleanup() {
    "$bin" quit >/dev/null 2>&1
    kill $mock $xvfb 2>/dev/null
    [ -n "${KEEP:-}" ] && cp -r "$t" "$KEEP"; rm -rf "$t"
}
trap cleanup EXIT

Xvfb :73 -screen 0 1600x1000x24 >/dev/null 2>&1 & xvfb=$!
export DISPLAY=:73
python3 "$here/desktop_mock.py" "$t/mock.log" & mock=$!
wait_for 'grep -q ready "$t/mock.log" 2>/dev/null && xdpyinfo >/dev/null 2>&1' || { echo "no X or mock"; exit 1; }

"$bin" 2>"$t/daemon.log" &
daemon=$!
ok 'tray item registered' 'wait_for "grep -q ^register \"$t/mock.log\""'
ok 'item properties' 'gdbus call --session -d "$(item)" -o /StatusNotifierItem -m org.freedesktop.DBus.Properties.Get org.kde.StatusNotifierItem Menu | grep -q MenuBar'
ok 'icon pixmaps 22..64' '[ "$(gdbus call --session -d "$(item)" -o /StatusNotifierItem -m org.freedesktop.DBus.Properties.Get org.kde.StatusNotifierItem IconPixmap | grep -o "(22, 22\|(32, 32\|(48, 48\|(64, 64" | wc -l)" -eq 4 ]'
layout=$(gdbus call --session -d "$(item)" -o /MenuBar -m com.canonical.dbusmenu.GetLayout -- 0 -1 '@as []')
ok 'menu items' 'echo "$layout" | tr -d "\n" | grep -q "Curuk 0\..*Open _Grid.*_Settings.*Open _Config File.*_Quit Curuk"'

menu 4
ok 'menu Settings opens the window' 'wait_for "[ -n \"\$(win)\" ]"'
xdotool windowactivate --sync "$(win)" 2>/dev/null; xdotool key Escape
ok 'Escape closes it' 'wait_for "[ -z \"\$(win)\" ]"'
# A launcher start (no terminal) while the daemon runs opens settings instead.
"$bin" </dev/null >/dev/null 2>&1 &
ok 'relaunch opens settings' 'wait_for "[ -n \"\$(win)\" ]" && [ "$(pgrep -fc "^$bin\$")" -le 2 ]'
"$bin" settings >/dev/null 2>&1 &
sleep 1
ok 'single settings window' '[ "$(xdotool search --name "^Curuk Settings$" | wc -l)" -eq 1 ]'
import -window root "$t/settings.png" 2>/dev/null && cp "$t/settings.png" "${SHOT:-/tmp/settings-gtk.png}"

w=$(win); xdotool windowactivate --sync "$w" 2>/dev/null; xdotool windowfocus --sync "$w"
xdotool key ctrl+a; xdotool type 'ctrl+bogus+x'; xdotool key Return
sleep 0.5
ok 'bad hotkey keeps the window open' '[ -n "$(win)" ] && grep -q "ctrl+alt+g" "$cfg"'
xdotool key ctrl+a; xdotool type 'ctrl+alt+k'
xdotool key alt+l alt+n alt+s ctrl+a; xdotool type '9'; xdotool key Return
ok 'save closes the window' 'wait_for "[ -z \"\$(win)\" ]"'
ok 'only changed keys written' 'grep -q "^open = \"ctrl+alt+k\"$" "$cfg" && grep -q "^scroll_step = 9$" "$cfg" && grep -q "^notify = false$" "$cfg" && ! grep -q "^tray" "$cfg"'
ok 'daemon reloaded' 'wait_for "grep -q \"config reloaded\" \"$t/daemon.log\""'
ok 'autostart entry' 'grep -q "^Exec=\".*curuk\"$" "$XDG_CONFIG_HOME/autostart/org.curuk.Curuk.desktop"'

sed -i 's/^notify = false$/notify = true/' "$cfg"; "$bin" reload >/dev/null
printf '[oops\n' >> "$cfg"; "$bin" reload >/dev/null
ok 'notification on a broken config' 'wait_for "grep -q \"title=Curuk settings not applied.*entry=org.curuk.Curuk\" \"$t/mock.log\""'
sed -i '$d' "$cfg"
printf 'tray = false\n' >> "$cfg"; "$bin" reload >/dev/null
ok 'tray=false removes the item' 'wait_for "grep -q ^vanished \"$t/mock.log\""'
sed -i 's/^tray = false$/tray = true/' "$cfg"; "$bin" reload >/dev/null
ok 'tray=true registers again' 'wait_for "[ \"\$(grep -c ^register \"$t/mock.log\")\" -eq 2 ]"'

"$bin" install >/dev/null
app="$XDG_DATA_HOME/applications/org.curuk.Curuk.desktop"
ok 'install writes launcher and icon' '[ -f "$app" ] && grep -q "^Icon=curuk$" "$app" && grep -q "<svg" "$XDG_DATA_HOME/icons/hicolor/scalable/apps/curuk.svg"'
if command -v desktop-file-validate >/dev/null; then ok 'launcher validates' 'desktop-file-validate "$app"'; fi
"$bin" uninstall >/dev/null
ok 'uninstall removes launcher, icon, autostart' '[ ! -e "$app" ] && [ ! -e "$XDG_DATA_HOME/icons/hicolor/scalable/apps/curuk.svg" ] && [ ! -e "$XDG_CONFIG_HOME/autostart/org.curuk.Curuk.desktop" ]'

menu 7
ok 'menu Quit stops the daemon' 'wait_for "! kill -0 $daemon 2>/dev/null"'
echo "result pass=$pass fail=$fail"
[ $fail -eq 0 ]
