# Console-session cost check for curukw.exe (tray build): idle CPU/memory, then N rounds of
# hotkey -> overlay visible and Enter -> fixture press (same ms clock as fixture.ps1).
param([int]$N = 20)
$D = "$env:TEMP\curuk"; Remove-Item "$D\ck.log","$D\perf.log" -ErrorAction SilentlyContinue
Add-Type @"
using System; using System.Runtime.InteropServices;
public static class K {
  [DllImport("user32.dll")] public static extern void keybd_event(byte vk, byte sc, uint f, UIntPtr x);
  [DllImport("user32.dll")] public static extern IntPtr FindWindow(string c, string t);
  [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr h);
  [DllImport("user32.dll")] public static extern bool SetCursorPos(int x, int y);
  [DllImport("user32.dll")] public static extern void mouse_event(uint f, int x, int y, uint d, UIntPtr e);
}
"@
function Key([byte]$v, [uint32]$up) { [K]::keybd_event($v, 0, $up, [UIntPtr]::Zero) }
function Log($s) { Add-Content "$D\perf.log" $s }
$c = Start-Process "$D\curukw.exe" -PassThru
$f = Start-Process powershell -ArgumentList "-NoProfile -ExecutionPolicy Bypass -WindowStyle Hidden -File $D\fixture.ps1" -PassThru
Start-Sleep 4; $c.Refresh(); $t0 = $c.TotalProcessorTime; Start-Sleep 10; $c.Refresh()
Log ("idle cpu_ms={0} ws_kb={1} private_kb={2} threads={3}" -f ($c.TotalProcessorTime - $t0).TotalMilliseconds, ($c.WorkingSet64 / 1KB), ($c.PrivateMemorySize64 / 1KB), $c.Threads.Count)
[K]::SetCursorPos(60, 400) | Out-Null; Start-Sleep -m 200; [K]::mouse_event(2,0,0,0,[UIntPtr]::Zero); [K]::mouse_event(4,0,0,0,[UIntPtr]::Zero); Start-Sleep -m 600
$sw = New-Object Diagnostics.Stopwatch
for ($i = 0; $i -lt $N; $i++) {
  Key 0x12 0; $sw.Restart(); Key 0xBA 0; Key 0xBA 2; Key 0x12 2
  do { $h = [K]::FindWindow("Curuk.Overlay", [NullString]::Value) } until (($h -ne [IntPtr]::Zero -and [K]::IsWindowVisible($h)) -or $sw.ElapsedMilliseconds -gt 2000)
  $open = $sw.Elapsed.TotalMilliseconds
  Start-Sleep -m 300; Key 0x51 0; Key 0x51 2; Start-Sleep -m 300
  Log ("enter {0:F3} open_ms {1:F2}" -f ([DateTimeOffset]::Now.ToUnixTimeMilliseconds() / 1000.0), $open)
  Key 0x0D 0; Key 0x0D 2; Start-Sleep -m 700 }
Start-Sleep 11; $c.Refresh(); Log ("after 11s idle ws_kb={0} private_kb={1}" -f ($c.WorkingSet64 / 1KB), ($c.PrivateMemorySize64 / 1KB))
Stop-Process -Id $f.Id -Force; Stop-Process -Id $c.Id -Force -ErrorAction SilentlyContinue
Log "finished"
