#!/bin/sh
# Runs tests/portal/portal_test against tests/portal/mock_portal.py on a private
# dbus-run-session. Exercises the production adapter (platform/linux/wayland/
# portal.c compiled with CURUK_WITH_PORTAL=1) through real libportal -> GIO ->
# D-Bus -> mock org.freedesktop.portal.Desktop.
#
# Usage: sh tests/portal/run.sh [path/to/portal_test]
set -eu

# Criticals abort the run: a CRITICAL from GLib/GIO is a real bug, not a log line.
G_DEBUG=${G_DEBUG:-fatal-criticals}
export G_DEBUG

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
BIN=$1

[ -n "$BIN" ] && [ -x "$BIN" ] || {
    echo "portal_test binary not found at '$BIN' (build: make TARGET_OS=Linux CURUK_WITH_WAYLAND=1 CURUK_WITH_PORTAL=1 build/tests/portal_test)" >&2
    exit 2
}

failures=0
for mode in success deny revoke scaled hidpi kde; do
    log=$(mktemp)
    MOCK_LOG=$log MOCK_MODE=$mode dbus-run-session -- sh -c '
        python3 "$1/tests/portal/mock_portal.py" &
        mock=$!
        i=0
        while ! grep -q MOCK_READY "$2" 2>/dev/null && [ $i -lt 100 ]; do
            sleep 0.05; i=$((i + 1))
        done
        MOCK_MODE=$3 MOCK_LOG=$2 "$4"
        rc=$?
        kill $mock 2>/dev/null || true
        exit $rc
    ' portal-test "$ROOT" "$log" "$mode" "$BIN" || failures=$((failures + 1))
    echo "--- $mode mock log"
    cat "$log"
    rm -f "$log"
done
exit $failures
