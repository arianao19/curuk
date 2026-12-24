# Taps and holds real movement keys against curuk.exe on this desktop, and checks
# where the pointer goes and what a window under it receives.
#   powershell -ExecutionPolicy Bypass -File tests\windows\glide.ps1 .\curuk.exe
param([string]$Exe = ".\curuk.exe")
$ErrorActionPreference = "Stop"
Add-Type -ReferencedAssemblies System.Windows.Forms, System.Drawing @"
using System; using System.Collections.Generic; using System.Runtime.InteropServices; using System.Windows.Forms;
public class Probe : Form {
  public static List<string> Wheel = new List<string>();
  protected override void WndProc(ref Message m) {
    if (m.Msg == 0x20A || m.Msg == 0x20E)
      Wheel.Add((m.Msg == 0x20A ? "v" : "h") + Math.Sign((short)(m.WParam.ToInt64() >> 16)) + ((m.WParam.ToInt64() & 4) != 0 ? " shift" : ""));
    base.WndProc(ref m);
  }
  [DllImport("user32.dll")] static extern void keybd_event(byte vk, byte scan, uint flags, UIntPtr extra);
  [DllImport("user32.dll")] static extern uint MapVirtualKeyA(uint code, uint type);
  public static void Key(byte vk, bool up) { keybd_event(vk, (byte)MapVirtualKeyA(vk, 0), up ? 2u : 0u, UIntPtr.Zero); }
}
"@
function Wait($ms) { $t = [Diagnostics.Stopwatch]::StartNew(); while ($t.ElapsedMilliseconds -lt $ms) { [Windows.Forms.Application]::DoEvents(); Start-Sleep -m 5 } }
function X { [Windows.Forms.Cursor]::Position.X }
function Tap($vk) { [Probe]::Key($vk, $false); Wait 30; [Probe]::Key($vk, $true); Wait 250 }
function Check($ok, $what) { if ($ok) { "ok: $what" } else { "FAIL: $what"; $script:failed = $true } }
$failed = $false
$form = New-Object Probe
$form.StartPosition = "Manual"; $form.TopMost = $true
$form.Bounds = [Windows.Forms.Screen]::PrimaryScreen.Bounds
$form.Show(); $form.Activate()
$daemon = Start-Process $Exe "--no-tray" -PassThru -WindowStyle Hidden
try {
  Wait 1500
  [Windows.Forms.Cursor]::Position = New-Object Drawing.Point 100, 300
  & $Exe panel; Wait 700
  $L = 0x4C; $J = 0x4A; $H = 0x48; $Shift = 0xA0
  Tap $L; Check ((X) -eq 101) "a tap moves one pixel (100 -> $(X))"
  # Key repeat as a keyboard sends it, so the lost-release guard sees a live key.
  [Probe]::Key($L, $false); Wait 500; $a = X; [Probe]::Key($L, $false); Wait 300; $b = X
  [Probe]::Key($L, $true); Wait 60; $c = X; Wait 400
  Check ($a -gt 103 -and ($b - $a) -gt ($a - 102)) "a held key glides and speeds up (102, $a, $b)"
  Check ((X) -eq $c) "it stops on release ($c, $(X))"
  [Probe]::Wheel.Clear()
  [Probe]::Key($Shift, $false); Tap $J; Tap $L; [Probe]::Key($Shift, $true); Wait 300
  $w = [Probe]::Wheel -join ","
  Check ($w -eq "v-1,h1") "Shift+j and Shift+l scroll down and right without Shift ($w)"
  [Probe]::Key($H, $false); Wait 1300; $m = X; Wait 1000; $n = X; Wait 300
  Check ((X) -eq $n) "without repeats a lost release ends the glide ($m, $n)"
  [Probe]::Key($H, $true); Tap 0x1B
} finally {
  & $Exe quit; Wait 500
  if (!$daemon.HasExited) { $daemon.Kill() }
  $form.Close()
}
if ($failed) { exit 1 }
