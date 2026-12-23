# Desktop-shell check in the logged-in session (run by shell.sh through an
# interactive scheduled task). Drives the real tray menu and settings window
# with UI Automation; leaves no Run value, shortcut or process behind.
param([string]$Dir = "$env:TEMP\curuk")
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName UIAutomationClient, UIAutomationTypes, System.Drawing
Add-Type @'
using System; using System.Runtime.InteropServices;
public static class W {
  [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern IntPtr FindWindow(string c, string n);
  [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr h, uint m, IntPtr w, IntPtr l);
  [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr h, IntPtr dc, uint f);
  [DllImport("user32.dll")] public static extern IntPtr GetDlgItem(IntPtr h, int id);
  [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern IntPtr SendMessage(IntPtr h, uint m, IntPtr w, string l);
  [DllImport("user32.dll", CharSet=CharSet.Unicode, EntryPoint="SendMessageW")] public static extern IntPtr GetText(IntPtr h, uint m, IntPtr w, System.Text.StringBuilder l);
  [StructLayout(LayoutKind.Sequential)] public struct RECT { public int L, T, R, B; }
}
'@
$log = "$Dir\shell.log"; Remove-Item $log -EA SilentlyContinue
$pass = 0; $fail = 0
function Check($name, $ok) {
  if ($ok) { $script:pass++; "PASS $name" | Add-Content $log } else { $script:fail++; "FAIL $name" | Add-Content $log }
}
$root = [Windows.Automation.AutomationElement]::RootElement
$TS = [Windows.Automation.TreeScope]
# Top-level windows are children of the root; a Descendants search of the
# whole desktop takes minutes on a busy 5K screen.
function Find($scope, $prop, $value, $secs = 5) {
  $cond = New-Object Windows.Automation.PropertyCondition($prop, $value)
  $where = if ($scope -eq $root) { $TS::Children } else { $TS::Descendants }
  $end = (Get-Date).AddSeconds($secs)
  do { $e = $scope.FindFirst($where, $cond); if ($e) { return $e }; Start-Sleep -Milliseconds 200 } while ((Get-Date) -lt $end)
  return $null
}
$NameP = [Windows.Automation.AutomationElement]::NameProperty
$IdP = [Windows.Automation.AutomationElement]::AutomationIdProperty
# WM_SETTEXT: the up-down buddy hides ValuePattern, and out-of-range text must still be testable.
function SetValue($win, $id, $text) {
  $h = [W]::GetDlgItem([IntPtr]$win.Current.NativeWindowHandle, $id)
  [W]::SendMessage($h, 0x000C, [IntPtr]::Zero, $text) | Out-Null
}
# BM_CLICK, as a mouse click would: buttons and checkboxes alike.
function GetValue($win, $id) {
  $b = New-Object System.Text.StringBuilder 2048
  [W]::GetText([W]::GetDlgItem([IntPtr]$win.Current.NativeWindowHandle, $id), 0x000D, [IntPtr]2048, $b) | Out-Null
  $b.ToString()
}
function Press($win, $id) {
  [W]::PostMessage([W]::GetDlgItem([IntPtr]$win.Current.NativeWindowHandle, $id), 0x00F5, [IntPtr]::Zero, [IntPtr]::Zero) | Out-Null
  Start-Sleep -Milliseconds 300
}
function Settings { Find $root $NameP 'Curuk Settings' 8 }
$exe = "$Dir\curuk.exe"; $exew = "$Dir\curukw.exe"; $cfg = "$Dir\c.toml"
$runKey = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Run'
$lnkPath = Join-Path ([Environment]::GetFolderPath('Programs')) 'Curuk.lnk'
# Never touch a real installation: stop if one exists.
if ((Get-ItemProperty $runKey -Name Curuk -EA SilentlyContinue) -or (Test-Path $lnkPath) -or
    (Get-Process curuk, curukw -EA SilentlyContinue)) {
  "FAIL existing Curuk installation or process; not testing" | Add-Content $log
  "result pass=0 fail=1" | Add-Content $log; 'finished' | Add-Content $log; exit 1
}

try {
  Set-Content $cfg "[keybindings]`nopen = `"`" # off`n[general]`nnotify = false # quiet`n" -Encoding ascii
  $d = Start-Process $exe -ArgumentList '-c', "`"$cfg`"" -PassThru -NoNewWindow `
       -RedirectStandardError "$Dir\daemon.log"
  Start-Sleep 2
  Check 'daemon running' (-not $d.HasExited)
  Check 'tray icon added' ((Get-Content "$Dir\daemon.log" -Raw) -notmatch 'notification-area icon unavailable')
  $tray = [W]::FindWindow('Curuk.Tray', [NullString]::Value)
  Check 'tray window exists' ($tray -ne [IntPtr]::Zero)
  if ($tray -eq [IntPtr]::Zero) { throw 'no tray window' }

  # Tray menu: same message the shell sends on right-click.
  [W]::PostMessage($tray, 0x8002, [IntPtr]1, [IntPtr]0x205) | Out-Null
  # Only the daemon's own popup: Windows keeps other hidden #32768 menus around.
  $menuCond = New-Object Windows.Automation.AndCondition(
    (New-Object Windows.Automation.PropertyCondition([Windows.Automation.AutomationElement]::ClassNameProperty, '#32768')),
    (New-Object Windows.Automation.PropertyCondition([Windows.Automation.AutomationElement]::ProcessIdProperty, $d.Id)))
  $end = (Get-Date).AddSeconds(5)
  do { $menu = $root.FindFirst($TS::Children, $menuCond); if (-not $menu) { Start-Sleep -Milliseconds 200 } } while (-not $menu -and (Get-Date) -lt $end)
  Check 'tray menu opens' ($null -ne $menu)
  if ($menu) {
    # Win32 menu items of a 32-bit process are not reliably exposed to 64-bit UIA; keep a picture.
    $r = $menu.Current.BoundingRectangle
    $bmp = New-Object Drawing.Bitmap ([int]$r.Width + 8), ([int]$r.Height + 8); $g = [Drawing.Graphics]::FromImage($bmp)
    $g.CopyFromScreen([int]$r.X - 4, [int]$r.Y - 4, 0, 0, $bmp.Size); $bmp.Save("$Dir\menu.png"); $g.Dispose(); $bmp.Dispose()
  }
  Add-Type -AssemblyName System.Windows.Forms
  [Windows.Forms.SendKeys]::SendWait('s')   # &Settings...
  $win = Settings
  Check 'tray Settings opens the window' ($null -ne $win)

  # Second settings process only raises the first.
  Start-Process $exew -ArgumentList '-c', "`"$cfg`"", 'settings'; Start-Sleep 2
  Check 'single settings window' (@(Get-Process curukw -EA SilentlyContinue).Count -eq 1)

  # Screenshot of the window alone.
  $h = [IntPtr]$win.Current.NativeWindowHandle; $r = New-Object W+RECT; [W]::GetWindowRect($h, [ref]$r) | Out-Null
  $bmp = New-Object Drawing.Bitmap ($r.R - $r.L), ($r.B - $r.T); $g = [Drawing.Graphics]::FromImage($bmp)
  $dc = $g.GetHdc(); [W]::PrintWindow($h, $dc, 2) | Out-Null; $g.ReleaseHdc($dc); $bmp.Save("$Dir\settings.png"); $g.Dispose(); $bmp.Dispose()
  "window: $($r.R - $r.L)x$($r.B - $r.T)" | Add-Content $log

  # Invalid step: error shown, window stays.
  SetValue $win 101 '99'; Press $win 1; Start-Sleep 1
  $status = (Find $win $IdP '107').Current.Name
  "status: $status" | Add-Content $log
  Check 'invalid step rejected' ($status -match '1 to 64' -and $null -ne (Settings))
  SetValue $win 100 'ctrl+alt+bad+x'; SetValue $win 101 '9'; Press $win 1; Start-Sleep 1
  Check 'invalid hotkey rejected' ((Find $win $IdP '107').Current.Name -match 'hotkey')

  # Valid save: changed keys only, comments kept elsewhere, daemon reloads, Run value written.
  SetValue $win 100 'ctrl+alt+shift+k'; SetValue $win 103 "notepad.exe`r`nC:\Tools\caf$([char]0xE9).exe"
  Press $win 106
  Press $win 1; Start-Sleep 2
  Check 'window closes after save' ($null -eq (Find $root $NameP 'Curuk Settings' 1))
  $text = Get-Content $cfg -Raw -Encoding UTF8
  "config:`n$text" | Add-Content $log
  Check 'config written' ($text -match 'open = "ctrl\+alt\+shift\+k"' -and $text -match 'scroll_step = 9' -and
                          $text -match 'notify = false # quiet' -and $text -match "caf$([char]0xE9)\.exe")
  Check 'daemon reloaded' ((Get-Content "$Dir\daemon.log" -Raw) -match 'config reloaded')
  $run = (Get-ItemProperty $runKey -Name Curuk -EA SilentlyContinue).Curuk
  "run: $run" | Add-Content $log
  Check 'sign-in entry uses curukw' ($run -match 'curukw\.exe')

  # Reopen: values read back, turn sign-in off again.
  Start-Process $exew -ArgumentList '-c', "`"$cfg`"", 'settings'; $win = Settings
  $apps = GetValue $win 103
  Check 'apps read back as UTF-8' ($apps -eq "notepad.exe`r`nC:\Tools\caf$([char]0xE9).exe")
  Press $win 106
  Press $win 1; Start-Sleep 2
  Check 'sign-in entry removed' ($null -eq (Get-ItemProperty $runKey -Name Curuk -EA SilentlyContinue))

  # Launching again from a launcher (no console) opens settings, not a second daemon.
  $rl = Start-Process $exew -ArgumentList '-c', "`"$cfg`"" -PassThru; $win = Settings
  "relaunch: exited=$($rl.HasExited) code=$(if ($rl.HasExited) { $rl.ExitCode }) window=$($null -ne $win) procs=$((Get-Process curuk, curukw -EA SilentlyContinue | ForEach-Object { $_.Name + ':' + $_.Id }) -join ',')" | Add-Content $log
  Check 'relaunch opens settings' ($null -ne $win -and @(Get-Process curuk -EA SilentlyContinue).Count -eq 1)
  if ($win) { Press $win 2 }

  # Start Menu shortcut.
  $lnk = $lnkPath
  & $exe install | Out-Null
  $target = if (Test-Path $lnk) { (New-Object -ComObject WScript.Shell).CreateShortcut($lnk).TargetPath } else { '' }
  Check 'install creates shortcut to curukw' ($target -match 'curukw\.exe$')
  & $exe uninstall | Out-Null
  Check 'uninstall removes shortcut' (-not (Test-Path $lnk))

  # Notification: a broken config with notify on raises a toast (Windows 10+) or balloon.
  (Get-Content $cfg -Raw) -replace 'notify = false # quiet', 'notify = true' | Set-Content $cfg -Encoding UTF8 -NoNewline
  & $exe -c $cfg reload | Out-Null
  Add-Content $cfg "[oops" -Encoding UTF8; & $exe -c $cfg reload | Out-Null
  Start-Sleep 2
  $sb = [Windows.Forms.Screen]::PrimaryScreen.Bounds
  $bmp = New-Object Drawing.Bitmap ([int]($sb.Width / 3)), ([int]($sb.Height / 3)); $g = [Drawing.Graphics]::FromImage($bmp)
  $g.CopyFromScreen($sb.Right - $bmp.Width, $sb.Bottom - $bmp.Height, 0, 0, $bmp.Size); $bmp.Save("$Dir\toast.png"); $g.Dispose(); $bmp.Dispose()
  $toast = Find $root $NameP 'New notification' 4
  "toast: $(if ($toast) { ($toast.FindAll($TS::Descendants, [Windows.Automation.Condition]::TrueCondition) | ForEach-Object { $_.Current.Name } | Where-Object { $_ }) -join ' | ' })" | Add-Content $log
  $dl = Get-Content "$Dir\daemon.log" -Raw
  Check 'notification sent' ($dl -match 'Curuk settings not applied' -and $dl -notmatch 'notification not shown')
  & $exe -c $cfg quit; Start-Sleep 1
  Check 'daemon quits' ($d.HasExited)
} catch {
  "ERROR $($_.Exception.Message) at $($_.InvocationInfo.ScriptLineNumber)" | Add-Content $log; $fail++
} finally {
  Get-Process curuk, curukw -EA SilentlyContinue | Stop-Process -Force
  Remove-ItemProperty $runKey -Name Curuk -EA SilentlyContinue
  Remove-Item $lnkPath -EA SilentlyContinue
  if (Test-Path "$Dir\daemon.log") { Get-Content "$Dir\daemon.log" | ForEach-Object { "daemon: $_" } | Add-Content $log }
  "result pass=$pass fail=$fail" | Add-Content $log
  'finished' | Add-Content $log
}
