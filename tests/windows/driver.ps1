# Drives curuk from inside the console session: hotkey, letter, action; screenshot with grid open.
param([string]$Seq, [string]$Dir = "$env:TEMP\curuk", [switch]$Second)
Add-Type @"
using System; using System.Runtime.InteropServices;
public static class K {
  [DllImport("user32.dll")] public static extern void keybd_event(byte vk, byte sc, uint f, UIntPtr x);
  [DllImport("user32.dll")] public static extern bool SetProcessDpiAwarenessContext(IntPtr v);
  [DllImport("user32.dll")] public static extern bool SetCursorPos(int x, int y);
  [DllImport("user32.dll")] public static extern void mouse_event(uint f, int x, int y, uint d, UIntPtr e);
  [DllImport("user32.dll")] public static extern uint GetDpiForSystem();
  [DllImport("user32.dll")] public static extern IntPtr FindWindow(string c, string t);
  [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr h, IntPtr dc, uint f);
}
"@
[K]::SetProcessDpiAwarenessContext([IntPtr](-4)) | Out-Null
Add-Type -AssemblyName System.Windows.Forms, System.Drawing
function Tap([byte]$vk) { [K]::keybd_event($vk,0,0,[UIntPtr]::Zero); Start-Sleep -m 30; [K]::keybd_event($vk,0,2,[UIntPtr]::Zero) }
function Hot { foreach ($v in 0x11,0x12) { [K]::keybd_event($v,0,0,[UIntPtr]::Zero) }; Tap 0x20; foreach ($v in 0x12,0x11) { [K]::keybd_event($v,0,2,[UIntPtr]::Zero) } }
# -Second: fixture on a non-primary monitor, cursor parked on the primary before each hotkey.
$pb = [Windows.Forms.Screen]::PrimaryScreen.Bounds
$b = if ($Second) { ([Windows.Forms.Screen]::AllScreens | Where-Object { -not $_.Primary } | Select-Object -First 1).Bounds } else { $pb }
function Park { if ($Second) { [K]::SetCursorPos($pb.X + [int]($pb.Width/2), $pb.Y + [int]($pb.Height/2)) | Out-Null; Start-Sleep -m 100 } }
"screen $($b.Width)x$($b.Height) at $($b.X) $($b.Y) sysdpi $([K]::GetDpiForSystem())" | Set-Content "$Dir\drv.log"
# Marker click focuses the fixture.
[K]::SetCursorPos($b.X + 60, $b.Y + [int]($b.Height/2)); Start-Sleep -m 200; [K]::mouse_event(2,0,0,0,[UIntPtr]::Zero); Start-Sleep -m 40; [K]::mouse_event(4,0,0,0,[UIntPtr]::Zero); Start-Sleep -m 600
# Layered overlays are invisible to screen copies; PrintWindow renders the grid itself.
Park; Hot; Start-Sleep -m 1500; $h = [K]::FindWindow("Curuk.Overlay", [NullString]::Value); $pw = New-Object Drawing.Bitmap $b.Width, $b.Height; $pg = [Drawing.Graphics]::FromImage($pw); $dc = $pg.GetHdc(); [K]::PrintWindow($h, $dc, 2) | Out-Null; $pg.ReleaseHdc($dc); $pw.Save("$Dir\grid.png"); Tap 0x1B; Start-Sleep -m 500
foreach ($it in $Seq.Split(" ")) { $k, $a = $it.Split(":")
  Park; Hot; Start-Sleep -m 500; Tap ([byte][char]$k.ToUpper()); Start-Sleep -m 400
  switch ($a) { "e" { Tap 0x0D } "m" { Tap 0x4D; Start-Sleep -m 300; Tap 0x1B } "y" { Tap 0x59 } "j" { Tap 0x4A; Start-Sleep -m 400; Tap 0x1B } "k" { Tap 0x4B; Start-Sleep -m 400; Tap 0x1B } }
  Start-Sleep -m 1200 }
"done" | Add-Content "$Dir\drv.log"
