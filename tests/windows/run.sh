#!/bin/sh
# Real-desktop Windows check over SSH: runs fixture + driver in the logged-in
# console session (an interactive scheduled task; SSH sessions have no desktop).
#   make TARGET_OS=Windows CC=x86_64-w64-mingw32-gcc-win32
#   WIN_HOST=user@pc sh tests/windows/run.sh "q:e p:m n:y g:j"   # e=Enter m=right y=double j/k=scroll c=3j s=stay r=repeat d=drag to t
#   WIN_HOST=user@pc sh tests/windows/run.sh --scale -2           # set scale step, 0 = recommended
#   WIN_SECOND=1 WIN_HOST=user@pc sh tests/windows/run.sh "q:e"  # window on monitor 2, cursor on 1
#   WIN_HOST=user@pc sh tests/windows/run.sh --perf                # idle cost + latency, needs curukw.exe
#   WIN_HOST=user@pc sh tests/windows/run.sh --clean
set -eu
: "${WIN_HOST:?set WIN_HOST}"
here=$(dirname "$0")
w() { ssh -o BatchMode=yes ${WIN_SSH_OPTS:-} "$WIN_HOST" "$@"; }
task() { w "schtasks /create /tn $1 /sc once /st 23:59 /it /f /tr \"powershell -NoProfile -ExecutionPolicy Bypass -WindowStyle Hidden -File %TEMP%\\curuk\\$2\" >nul && schtasks /run /tn $1 >nul"; }
case "${1:-}" in
  --clean) w 'schtasks /delete /tn curukTest /f & schtasks /delete /tn curukDpi /f & schtasks /delete /tn curukPerf /f & taskkill /im curuk.exe /f 2>nul & taskkill /im curukw.exe /f 2>nul & rmdir /s /q "%TEMP%\curuk"'; exit 0 ;;
  --perf) w 'if not exist "%TEMP%\curuk" mkdir "%TEMP%\curuk"'
    scp -q -o BatchMode=yes ${WIN_SSH_OPTS:-} curukw.exe "$here"/fixture.ps1 "$here"/perf.ps1 "$WIN_HOST:AppData/Local/Temp/curuk/"
    task curukPerf perf.ps1; sleep 40; until w 'type "%TEMP%\curuk\perf.log"' 2>/dev/null | grep -q finished; do sleep 3; done
    w 'type "%TEMP%\curuk\perf.log" & echo ---- & type "%TEMP%\curuk\ck.log"' | python3 -c '
import sys, statistics as st
perf, ck = sys.stdin.read().split("----")
enters = [float(l.split()[1]) for l in perf.splitlines() if l.startswith("enter")]
opens = [float(l.split()[3]) for l in perf.splitlines() if l.startswith("enter")]
press = [float(l.split()[0]) for l in ck.splitlines() if " press Left" in l]
lat = [1000 * min(p - e for p in press if p >= e) for e in enters if any(p >= e for p in press)]
q = lambda v: "n=%d p50=%.1f p95=%.1f max=%.1f ms" % (len(v), st.median(v), sorted(v)[int(0.95 * (len(v) - 1))], max(v)) if v else "n=0"
print("\n".join(l for l in perf.splitlines() if l.startswith(("idle", "after"))))
print("hotkey->overlay visible:", q(opens)); print("Enter->fixture press:", q(lat))'
    exit 0 ;;
  --scale) task curukDpi "dpi.ps1 -Set $2"; sleep 10; w 'type "%TEMP%\curuk\dpi.log"'; exit 0 ;;
esac
SEQ="$1"; N=$(echo "$SEQ" | wc -w)
w 'if not exist "%TEMP%\curuk" mkdir "%TEMP%\curuk"'
scp -q -o BatchMode=yes ${WIN_SSH_OPTS:-} curuk.exe "$here"/fixture.ps1 "$here"/driver.ps1 "$here"/run.ps1 "$here"/dpi.ps1 "$WIN_HOST:AppData/Local/Temp/curuk/"
w 'del /q "%TEMP%\curuk\drv.log" 2>nul'
task curukTest "run.ps1 -Seq \\\"$SEQ\\\"${WIN_SECOND:+ -Second}"
sleep $((14 + N * 3)); until w 'type "%TEMP%\curuk\drv.log"' 2>/dev/null | grep -q finished; do sleep 3; done
log=$(mktemp); w 'type "%TEMP%\curuk\ck.log"' >"$log"
w 'type "%TEMP%\curuk\drv.log" & type "%TEMP%\curuk\aw.log"' | grep -E 'screen|awareness|topmost'
w 'type "%TEMP%\curuk\drv.log"' | grep -q 'topmost 1' || { echo 'grid opened behind other windows' >&2; exit 1; }
set -- $(w 'type "%TEMP%\curuk\drv.log"' | head -1 | sed 's/screen \([0-9]*\)x\([0-9]*\) at \(-*[0-9]*\) \(-*[0-9]*\).*/\3 \4 \1 \2/')
[ $# -eq 4 ] || { echo "driver produced no screen line; inspect %TEMP%\\curuk on $WIN_HOST" >&2; exit 1; }
python3 "$here/score.py" "$log" "$SEQ" "$1" "$2" "$3" "$4"; rm -f "$log"
