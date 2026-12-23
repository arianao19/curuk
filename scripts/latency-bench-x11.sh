#!/bin/sh
# MOVE probe on Linux/X11: command->cursor-observed time for the `move` IPC.
# Distinct from human/task latency; the perf gate uses a fixed standard.

set -eu

BIN="./curuk"
N=100
TIMEOUT_MS=200
SLEEP_S=0.001
MAX_P95_MS=""
MAX_AVG_MS=""
MAX_TIMEOUTS=""

while [ $# -gt 0 ]; do
	case "$1" in
	-b|--bin)
		BIN="$2"
		shift 2
		;;
	-n|--iterations)
		N="$2"
		shift 2
		;;
	-t|--timeout-ms)
		TIMEOUT_MS="$2"
		shift 2
		;;
	--max-p95-ms)
		MAX_P95_MS="$2"
		shift 2
		;;
	--max-avg-ms)
		MAX_AVG_MS="$2"
		shift 2
		;;
	--max-timeouts)
		MAX_TIMEOUTS="$2"
		shift 2
		;;
	*)
		printf 'usage: %s [-b curuk_bin] [-n iterations] [-t timeout_ms] [--max-p95-ms v] [--max-avg-ms v] [--max-timeouts n]\n' "$0" >&2
		exit 1
		;;
	esac
done

if [ "$(uname -s)" != "Linux" ]; then
	printf 'error: latency-bench-x11.sh currently supports Linux/X11 only\n' >&2
	exit 1
fi

if [ -z "${DISPLAY:-}" ]; then
	printf 'error: DISPLAY is not set (X11 session required)\n' >&2
	exit 1
fi

if ! command -v xdotool >/dev/null 2>&1; then
	printf 'error: xdotool is required\n' >&2
	printf 'hint: pacman -S xdotool  or  apt install xdotool\n' >&2
	exit 1
fi

if [ ! -x "$BIN" ]; then
	printf 'error: curuk binary not executable: %s\n' "$BIN" >&2
	exit 1
fi

if ! "$BIN" --version >/dev/null 2>&1; then
	printf 'error: cannot execute %s\n' "$BIN" >&2
	exit 1
fi

# Liveness check: a zero scroll is a harmless IPC no-op on a running daemon.
if ! "$BIN" scroll 0 0 >/dev/null 2>&1; then
	printf 'error: no running curuk instance found\n' >&2
	printf 'hint: start daemon first, then rerun benchmark\n' >&2
	exit 1
fi

tmp="$(mktemp)"
trap 'rm -f "$tmp"' EXIT

now_ns() {
	date +%s%N
}

now_sample() {
	# Prefer the shell's timestamps: on BSD/macOS `date +%s%N` has no nanoseconds.
	if [ -n "${EPOCHREALTIME:-}" ]; then
		stamp="$(printf '%s' "$EPOCHREALTIME" | tr -d '.')"
	elif t="$(date +%s%N 2>/dev/null)" && [ "${#t}" -gt 10 ] && [ "${t%N}" = "$t" ]; then
		stamp="$t"
	else
		printf '%s000000000\n' "$(date +%s)"
	fi
	printf '%s\n' "$stamp"
}

arrived() {
	tx="$1"
	ty="$2"
	xy="$(xdotool getmouselocation --shell 2>/dev/null || true)"
	x="$(printf '%s\n' "$xy" | awk -F= '/^X=/{print $2}')"
	y="$(printf '%s\n' "$xy" | awk -F= '/^Y=/{print $2}')"
	[ -n "$x" ] && [ -n "$y" ] && [ "$x" = "$tx" ] && [ "$y" = "$ty" ]
}

timeout_ns=$((TIMEOUT_MS * 1000000))
misses=0
i=0
while [ "$i" -lt "$N" ]; do
	tx=$((200 + (i % 19) * 37))
	ty=$((120 + (i % 17) * 29))

	t0="$(now_sample)"
	"$BIN" move "$tx" "$ty" >/dev/null

	while :; do
		# Timestamp the observation, not the previous poll: the sample includes
		# the time the cursor was already at the target before we looked.
		if arrived "$tx" "$ty"; then
			t1="$(now_sample)"
			printf '%s\n' "$((t1 - t0))" >>"$tmp"
			break
		fi
		t1="$(now_sample)"
		dt=$((t1 - t0))
		if [ "$dt" -ge "$timeout_ns" ]; then
			misses=$((misses + 1))
			break
		fi
		sleep "$SLEEP_S"
	done

	i=$((i + 1))
done

count="$(wc -l <"$tmp" | tr -d ' ')"
if [ "$count" -eq 0 ]; then
	printf 'error: no successful samples (%s timeouts)\n' "$misses" >&2
	exit 2
fi

summary="$(sort -n "$tmp" | awk '
{
	a[NR]=$1
	sum+=$1
}
END {
	n=NR
	p50i=int((n+1)*0.50); if (p50i < 1) p50i=1; if (p50i > n) p50i=n
	p95i=int((n+1)*0.95); if (p95i < 1) p95i=1; if (p95i > n) p95i=n
	printf "%d %.0f %.0f %.0f %.0f %.0f", n, a[1], a[p50i], a[p95i], a[n], sum/n
}')"

set -- $summary
ok="$1"
min_ns="$2"
p50_ns="$3"
p95_ns="$4"
max_ns="$5"
avg_ns="$6"

to_ms() {
	awk -v n="$1" 'BEGIN { printf "%.3f", n/1000000 }'
}

printf '== curuk IPC MOVE probe (Linux/X11) ==\n'
printf 'note: MOVE probe = command->cursor arrived via X11 polling + 1ms sleep; ceil/transport only, NOT human or task latency\n'
printf 'samples: %s/%s (timeouts: %s, timeout_ms: %s)\n' "$ok" "$N" "$misses" "$TIMEOUT_MS"
printf 'min: %s ms\n' "$(to_ms "$min_ns")"
printf 'p50: %s ms\n' "$(to_ms "$p50_ns")"
printf 'p95: %s ms\n' "$(to_ms "$p95_ns")"
printf 'max: %s ms\n' "$(to_ms "$max_ns")"
printf 'avg: %s ms\n' "$(to_ms "$avg_ns")"

p95_ms="$(to_ms "$p95_ns")"
avg_ms="$(to_ms "$avg_ns")"

fail=0
if [ -n "$MAX_P95_MS" ]; then
	if ! awk -v v="$p95_ms" -v max="$MAX_P95_MS" 'BEGIN { exit !(v <= max) }'; then
		printf 'PERF_FAIL: p95 %.3f ms > max %.3f ms\n' "$p95_ms" "$MAX_P95_MS" >&2
		fail=1
	fi
fi

if [ -n "$MAX_AVG_MS" ]; then
	if ! awk -v v="$avg_ms" -v max="$MAX_AVG_MS" 'BEGIN { exit !(v <= max) }'; then
		printf 'PERF_FAIL: avg %.3f ms > max %.3f ms\n' "$avg_ms" "$MAX_AVG_MS" >&2
		fail=1
	fi
fi

if [ -n "$MAX_TIMEOUTS" ]; then
	if [ "$misses" -gt "$MAX_TIMEOUTS" ]; then
		printf 'PERF_FAIL: timeouts %d > max %d\n' "$misses" "$MAX_TIMEOUTS" >&2
		fail=1
	fi
fi

if [ "$fail" -ne 0 ]; then
	exit 3
fi
