# Reads or sets primary-monitor scale via SPI_{GET,SET}LOGICALDPIOVERRIDE (relative to recommended).
param([string]$Set = "")
Add-Type @"
using System; using System.Runtime.InteropServices;
public static class D { [DllImport("user32.dll")] public static extern bool SystemParametersInfo(uint a, int b, ref int c, uint d);
  [DllImport("user32.dll")] public static extern bool SetProcessDpiAwarenessContext(IntPtr v);
  [DllImport("user32.dll")] public static extern uint GetDpiForSystem(); }
"@
[D]::SetProcessDpiAwarenessContext([IntPtr](-4)) | Out-Null
$o = "$env:TEMP\curuk\dpi.log"; $v = 0
if ($Set -ne "") { $z = 0; [D]::SystemParametersInfo(0x9F, [int]$Set, [ref]$z, 1) | Out-Null; Start-Sleep 3 }
[D]::SystemParametersInfo(0x9E, 0, [ref]$v, 0) | Out-Null
Add-Type -AssemblyName System.Windows.Forms
$s = ([Windows.Forms.Screen]::AllScreens | % { "$($_.DeviceName) $($_.Bounds.Width)x$($_.Bounds.Height) primary=$($_.Primary)" }) -join "; "
"rel=$v sysdpi=$([D]::GetDpiForSystem()) screens: $s" | Set-Content $o
