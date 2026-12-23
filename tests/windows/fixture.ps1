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
# Logs SC_KEYMENU: the hotkey's Alt release must not put the app in its menu.
Add-Type -ReferencedAssemblies System.Windows.Forms, System.Drawing @"
using System; using System.Windows.Forms;
public class Target : Form {
  public int Menus; public Action<string> Log = delegate {};
  protected override void WndProc(ref Message m) { if (m.Msg == 0x112 && ((long)m.WParam & 0xFFF0) == 0xF100) Menus++;
    if (m.Msg == 0x200 && ((long)m.WParam & 1) != 0) { long l = (long)m.LParam; var q = PointToScreen(new System.Drawing.Point((short)l, (short)(l >> 16))); Log("drag " + q.X + " " + q.Y); }
    base.WndProc(ref m); }
}
"@
$f = New-Object Target
if ($Second) { $f.StartPosition = "Manual"; $f.Location = ([Windows.Forms.Screen]::AllScreens | Where-Object { -not $_.Primary } | Select-Object -First 1).Bounds.Location }
$f.Text = "curuk-target"; $f.WindowState = "Maximized"; $f.TopMost = $false
function L($s) { Add-Content -Path $Log -Value ("{0:F3} {1}" -f ([DateTimeOffset]::Now.ToUnixTimeMilliseconds()/1000.0), $s) }
# The event's own point, not where the cursor has moved to since.
function At($e) { $p = $f.PointToScreen($e.Location); "$($p.X) $($p.Y)" }
$f.Add_Shown({ $r = New-Object N+RECT; [N]::GetWindowRect($f.Handle, [ref]$r) | Out-Null
  L ("rect $($r.L) $($r.T) $($r.R) $($r.B) dpi $([N]::GetDpiForWindow($f.Handle))"); $f.Activate() })
$f.Add_MouseDown({ param($s,$e) L ("press $($e.Button) $($e.Clicks) " + (At $e)) })
$f.Add_MouseUp({ param($s,$e) L ("release $($e.Button) " + (At $e)); L "menus $($f.Menus)" })
$f.Log = { param($m) L $m }
$f.Add_MouseWheel({ param($s,$e) L ("scroll $($e.Delta) " + (At $e)) })
$f.Add_KeyDown({ param($s,$e) L ("key $($e.KeyCode)") })
[Windows.Forms.Application]::Run($f)
