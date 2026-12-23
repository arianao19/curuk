# DPI-aware click logger: logs its window rect and every button/wheel event in physical screen px.
param([string]$Log = "$env:TEMP\curuk\ck.log", [switch]$Second)
Add-Type @"
using System; using System.Runtime.InteropServices;
public static class N {
  [DllImport("user32.dll")] public static extern bool SetProcessDpiAwarenessContext(IntPtr v);
  [DllImport("user32.dll")] public static extern uint GetDpiForWindow(IntPtr h);
  [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
  [StructLayout(LayoutKind.Sequential)] public struct RECT { public int L, T, R, B; }
}
"@
[N]::SetProcessDpiAwarenessContext([IntPtr](-4)) | Out-Null
Add-Type -AssemblyName System.Windows.Forms
$f = New-Object Windows.Forms.Form
if ($Second) { $f.StartPosition = "Manual"; $f.Location = ([Windows.Forms.Screen]::AllScreens | Where-Object { -not $_.Primary } | Select-Object -First 1).Bounds.Location }
$f.Text = "curuk-target"; $f.WindowState = "Maximized"; $f.TopMost = $false
function L($s) { Add-Content -Path $Log -Value ("{0:F3} {1}" -f ([DateTimeOffset]::Now.ToUnixTimeMilliseconds()/1000.0), $s) }
function Pos { $p = [Windows.Forms.Cursor]::Position; "$($p.X) $($p.Y)" }
$f.Add_Shown({ $r = New-Object N+RECT; [N]::GetWindowRect($f.Handle, [ref]$r) | Out-Null
  L ("rect $($r.L) $($r.T) $($r.R) $($r.B) dpi $([N]::GetDpiForWindow($f.Handle))"); $f.Activate() })
$f.Add_MouseDown({ param($s,$e) L ("press $($e.Button) $($e.Clicks) " + (Pos)) })
$f.Add_MouseUp({ param($s,$e) L ("release $($e.Button) " + (Pos)) })
$f.Add_MouseWheel({ param($s,$e) L ("scroll $($e.Delta) " + (Pos)) })
$f.Add_KeyDown({ param($s,$e) L ("key $($e.KeyCode)") })
[Windows.Forms.Application]::Run($f)
