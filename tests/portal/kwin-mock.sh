#!/bin/sh
# KWin --virtual + mock RemoteDesktop portal: reports which overlay role the
# portal route picks, and that the grid opens again after the session ended. Not consent, not real input. Linux only, needs
# kwin_wayland, python3-dbus, a curuk built with CURUK_WITH_PORTAL=1.
# In a container, set KWIN to a copy without file capabilities.
# Usage: [KWIN=path] dbus-run-session -- sh tests/portal/kwin-mock.sh [srcdir]
set -u
src=${1:-.}
r=$(mktemp -d); export XDG_RUNTIME_DIR=$r LANG=C.UTF-8 MOCK_MODE=revoke MOCK_LOG=$r/mock.log
unset DISPLAY WAYLAND_DISPLAY
cu= wm= mock=
trap 'kill $cu $wm $mock 2>/dev/null; rm -rf "$r"' EXIT
python3 "$src/tests/portal/mock_portal.py" >/dev/null 2>&1 & mock=$!
${KWIN:-kwin_wayland} --virtual --socket curuk-h --width 1280 --height 800 --no-lockscreen >"$r/kwin.log" 2>&1 & wm=$!
for i in $(seq 50); do test -S "$r/curuk-h" && grep -q MOCK_READY "$r/mock.log" 2>/dev/null && break; sleep .1; done
export WAYLAND_DISPLAY=curuk-h
WAYLAND_DEBUG=client CURUK_BACKEND=wayland "$src/curuk" >"$r/curuk.log" 2>&1 & cu=$!
sleep 1.5; "$src/curuk" panel >/dev/null 2>&1; sleep 1
printf 'ready=%s\n' "$(grep -c 'ready (Linux/Wayland' "$r/curuk.log")"
layers=$(grep -c 'get_layer_surface' "$r/curuk.log")
gdbus call --session --dest org.freedesktop.portal.Desktop --object-path /org/freedesktop/portal/desktop \
  --method org.freedesktop.portal.Mock.RevokeSession >/dev/null
sleep .5; "$src/curuk" panel >/dev/null 2>&1; sleep 1
printf 'reopened after the session ended=%s\n' "$(($(grep -c 'get_layer_surface' "$r/curuk.log") - layers))"
printf 'layer_surface=%s xdg_toplevel=%s\n' "$layers" "$(grep -c 'get_toplevel' "$r/curuk.log")"
grep -E 'WARN|ERROR|curuk:' "$r/curuk.log" | grep -v ' -> \| <- ' | head -5
