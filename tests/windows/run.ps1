# Console-session entry point: starts curuk + fixture, runs the driver, records DPI awareness.
param([string]$Seq, [switch]$Second)
$D = "$env:TEMP\curuk"; Remove-Item "$D\ck.log","$D\drv.log","$D\grid.png","$D\curuk.log" -ErrorAction SilentlyContinue
Get-Process curuk -ErrorAction SilentlyContinue | Stop-Process -Force
$c = Start-Process "$D\curuk.exe" -RedirectStandardError "$D\curuk.log" -PassThru -WindowStyle Hidden
$f = Start-Process powershell -ArgumentList "-NoProfile -ExecutionPolicy Bypass -WindowStyle Hidden -File $D\fixture.ps1$(if ($Second) { ' -Second' })" -PassThru
Start-Sleep 4
Add-Type 'using System; using System.Runtime.InteropServices; public static class P { [DllImport("shcore.dll")] public static extern int GetProcessDpiAwareness(IntPtr h, out int v); }'
$aw = -1; [P]::GetProcessDpiAwareness($c.Handle, [ref]$aw) | Out-Null; "awareness $aw" | Set-Content "$D\aw.log"
& "$D\driver.ps1" -Seq $Seq -Second:$Second
Start-Sleep 1; Stop-Process -Id $f.Id -Force; Stop-Process -Id $c.Id -Force -ErrorAction SilentlyContinue
"finished" | Add-Content "$D\drv.log"
