#!/bin/sh
# Desktop shell (tray, settings, sign-in, Start Menu) on a real Windows desktop over SSH.
#   make TARGET_OS=Windows CC=i686-w64-mingw32-gcc all   # curuk.exe + curukw.exe
#   WIN_HOST=user@pc sh tests/windows/shell.sh            # prints shell.log, saves settings.png
#   WIN_HOST=user@pc sh tests/windows/shell.sh --clean    # stop and remove a stuck run
set -eu
: "${WIN_HOST:?set WIN_HOST}"
here=$(dirname "$0")
w() { ssh -o BatchMode=yes ${WIN_SSH_OPTS:-} "$WIN_HOST" "$@"; }
# PowerShell through -EncodedCommand: no cmd/ssh quoting in the way.
ps() { w "powershell -NoProfile -EncodedCommand $(printf '%s' "$1" | iconv -t UTF-16LE | base64 | tr -d '\n')" 2>/dev/null; }
# Stop the test and remove only what points into its folder (never a real install).
CLEAN='$ProgressPreference = "SilentlyContinue"; $t = "$env:TEMP\curuk"
Get-CimInstance Win32_Process -Filter "Name=`"curuk.exe`" or Name=`"curukw.exe`" or Name=`"powershell.exe`"" | Where-Object { $_.CommandLine -like "*$t\shell.ps1*" -or $_.ExecutablePath -like "$t\*" } |
  ForEach-Object { Stop-Process -Id $_.ProcessId -Force -EA SilentlyContinue }
schtasks /delete /tn curukShell /f 2>$null | Out-Null
$run = "HKCU:\Software\Microsoft\Windows\CurrentVersion\Run"
if ((Get-ItemProperty $run -Name Curuk -EA SilentlyContinue).Curuk -like "*$t\*") { Remove-ItemProperty $run -Name Curuk }
$lnk = Join-Path ([Environment]::GetFolderPath("Programs")) "Curuk.lnk"
if ((Test-Path $lnk) -and (New-Object -ComObject WScript.Shell).CreateShortcut($lnk).TargetPath -like "$t\*") { Remove-Item $lnk }
Start-Sleep 1; Remove-Item $t -Recurse -Force -EA SilentlyContinue
"clean: processes=" + @(Get-Process curuk, curukw -EA SilentlyContinue).Count + " folder=" + (Test-Path $t)'
if [ "${1:-}" = --clean ]; then ps "$CLEAN"; exit 0; fi
ps "$CLEAN" >/dev/null
w 'if not exist "%TEMP%\curuk" mkdir "%TEMP%\curuk"'
scp -q -o BatchMode=yes ${WIN_SSH_OPTS:-} curuk.exe curukw.exe "$here"/shell.ps1 "$WIN_HOST:AppData/Local/Temp/curuk/"
w 'del /q "%TEMP%\curuk\shell.log" 2>nul'
w 'schtasks /create /tn curukShell /sc once /st 23:59 /it /f /tr "powershell -NoProfile -ExecutionPolicy Bypass -WindowStyle Hidden -File %TEMP%\curuk\shell.ps1" >nul && schtasks /run /tn curukShell >nul'
sleep 20; i=0
until w 'type "%TEMP%\curuk\shell.log"' 2>/dev/null | grep -q finished; do
  i=$((i + 1)); [ $i -lt 40 ] || { echo "timed out" >&2; break; }; sleep 3
done
w 'type "%TEMP%\curuk\shell.log"'
scp -q -o BatchMode=yes ${WIN_SSH_OPTS:-} "$WIN_HOST:AppData/Local/Temp/curuk/settings.png" "${SHOT:-settings-windows.png}" 2>/dev/null || true
scp -q -o BatchMode=yes ${WIN_SSH_OPTS:-} "$WIN_HOST:AppData/Local/Temp/curuk/menu.png" "${MENU_SHOT:-menu-windows.png}" 2>/dev/null || true
scp -q -o BatchMode=yes ${WIN_SSH_OPTS:-} "$WIN_HOST:AppData/Local/Temp/curuk/toast.png" "${TOAST_SHOT:-toast-windows.png}" 2>/dev/null || true
ps "$CLEAN"
