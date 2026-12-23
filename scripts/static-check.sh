#!/bin/sh
# Lightweight static checks and retired-surface guards.

set -eu

ROOT_DIR="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT_DIR"

fail=0

check_absent() {
	pattern="$1"
	label="$2"
	matches="$(find src platform -type f \( -name '*.c' -o -name '*.h' -o -name '*.m' \) \
		-exec grep -En "$pattern" {} + || true)"
	if [ -n "$matches" ]; then
		echo "static-check: forbidden pattern detected: $label" >&2
		printf '%s\n' "$matches" >&2
		fail=1
	fi
}

check_absent '(^|[^[:alnum:]_])gets[[:space:]]*\(' 'gets()'
check_absent '(^|[^[:alnum:]_])strcat[[:space:]]*\(' 'strcat()'
check_absent '(^|[^[:alnum:]_])sprintf[[:space:]]*\(' 'sprintf()'
check_absent '(^|[^[:alnum:]_])vsprintf[[:space:]]*\(' 'vsprintf()'
check_absent '(^|[^[:alnum:]_])(TODO|FIXME|XXX)([^[:alnum:]_]|$)' 'TODO/FIXME/XXX markers'

for retired in command.c grid.c hints.c marks.c mark_store.c scroll.c mode_dispatch.c \
               action_store.c action_store.h; do
	if [ -e "src/$retired" ]; then
		echo "static-check: retired source present: src/$retired" >&2
		fail=1
	fi
done

check_absent 'MODE_(COMMAND|GRID|GRID_RECURSIVE|HINTS|MARKS|SCROLL)' 'retired interaction modes'
check_absent '(grid_activate|hints_activate|marks_activate|scroll_activate|command_activate|mark_store_)' 'retired state machines'
check_absent '(ACTIVATE_GRID|ACTIVATE_HINTS|activate_grid|activate_hints)' 'retired IPC aliases'

for f in src/main.c src/config.c src/ipc_parse.c src/ipc_command.c src/panel.c \
         tests/core_test.c Makefile example.toml README.md HOWTO.md \
         scripts/quality-gate.sh scripts/smoke-x11.sh \
         scripts/smoke-wayland.sh .github/workflows/ci.yml; do
	if [ ! -f "$f" ]; then
		echo "static-check: required file missing: $f" >&2
		fail=1
	fi
done

if [ "$fail" -ne 0 ]; then
	exit 1
fi

echo "static-check passed"
