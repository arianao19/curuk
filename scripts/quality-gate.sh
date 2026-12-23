#!/bin/sh
# Run deterministic quality gates and emit a machine-readable report.

set -eu

MAKE_CMD="${CURUK_MAKE:-make}"
REPORT_DIR="build"
REPORT_FILE="$REPORT_DIR/quality-report.txt"
TMP_REPORT="$(mktemp)"

trap 'rm -f "$TMP_REPORT"' EXIT

append_report() {
	printf '%s\n' "$1" >> "$TMP_REPORT"
}

now_ns() {
	stamp="$(date +%s%N)"
	case "$stamp" in
	*[!0-9]*) printf '%s000000000\n' "$(date +%s)" ;;
	*) printf '%s\n' "$stamp" ;;
	esac
}

build_tree() {
	"$MAKE_CMD" clean && "$MAKE_CMD" all
}

run_gate() {
	name="$1"
	shift
	start_ns="$(now_ns)"
	if "$@"; then
		status="pass"
	else
		status="fail"
	fi
	end_ns="$(now_ns)"
	dur_ms="$(awk -v a="$start_ns" -v b="$end_ns" 'BEGIN { printf "%.3f", (b-a)/1000000 }')"
	line="$(printf '%s=%s duration_ms=%s' "$name" "$status" "$dur_ms")"
	printf '%s\n' "$line"
	append_report "$line"
	[ "$status" = "pass" ]
}

append_report "quality_gate_version=1"
append_report "timestamp_utc=$(date -u +%Y-%m-%dT%H:%M:%SZ)"

run_gate deps_check "$MAKE_CMD" deps-check
run_gate build build_tree
run_gate tests "$MAKE_CMD" test
run_gate static_check ./scripts/static-check.sh

if command -v cppcheck >/dev/null 2>&1; then
	run_gate cppcheck "$MAKE_CMD" check
else
	line='cppcheck=skipped duration_ms=0.000 reason=cppcheck_missing'
	printf '%s\n' "$line"
	append_report "$line"
fi

if [ "${CURUK_SKIP_WAYLAND_GATE:-0}" != 1 ] && [ "$(uname -s)" = Linux ] && command -v wayland-scanner >/dev/null 2>&1; then
	run_gate wayland_build sh -c 'make clean && make -j2 CURUK_WITH_WAYLAND=1 && make test CURUK_WITH_WAYLAND=1'
else
	line='wayland_build=skipped duration_ms=0.000 reason=not_linux_or_wayland_scanner_missing'
	printf '%s\n' "$line"
	append_report "$line"
fi

printf 'quality_gate_result=pass\n'
append_report "quality_gate_result=pass"

mkdir -p "$REPORT_DIR"
cp "$TMP_REPORT" "$REPORT_FILE"
