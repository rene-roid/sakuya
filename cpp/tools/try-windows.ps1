# Installs the app from the installer in a folder, starts it as a user would, and saves what the screen shows in
# window.png. Fails when the window has no web view, so when the page went to the browser instead.
param([string]$Dist)
$ErrorActionPreference = 'Stop'
$installer = (Get-ChildItem "$Dist/Sakuya-*-win-x64.exe")[0].FullName
Start-Process $installer -ArgumentList '/S', '/currentuser' -Wait
$app = "$env:LOCALAPPDATA\Programs\Sakuya\Sakuya.exe"
if (-not (Test-Path $app)) { $app = (Get-ChildItem "$env:LOCALAPPDATA\Programs", $env:ProgramFiles -Recurse -Filter Sakuya.exe)[0].FullName }
Start-Process $app

$base = 'http://127.0.0.1:3777'
for ($i = 0; $i -lt 60; $i++) { try { Invoke-RestMethod "$base/api/health" | Out-Null; break } catch { Start-Sleep 1 } }
Invoke-RestMethod "$base/api/settings" -Method Patch -ContentType 'application/json' -Body '{"ui_style_chosen":"1"}' | Out-Null

Add-Type -AssemblyName System.Windows.Forms, System.Drawing
Add-Type @'
using System; using System.Runtime.InteropServices; using System.Text;
public static class Win {
  public struct Rect { public int Left, Top, Right, Bottom; }
  [DllImport("user32.dll", CharSet = CharSet.Unicode)] public static extern IntPtr FindWindow(string type, string title);
  [DllImport("user32.dll", CharSet = CharSet.Unicode)] public static extern IntPtr FindWindowEx(IntPtr parent, IntPtr after, string type, string title);
  [DllImport("user32.dll")] public static extern bool GetClientRect(IntPtr window, out Rect rect);
  [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr window, out Rect rect);
  [DllImport("user32.dll")] public static extern bool IsZoomed(IntPtr window);
  [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr window);
  [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
  [DllImport("user32.dll")] public static extern bool SetCursorPos(int x, int y);
  [DllImport("user32.dll")] public static extern bool MoveWindow(IntPtr window, int x, int y, int width, int height, bool draw);
  [DllImport("user32.dll")] public static extern void mouse_event(uint flags, int dx, int dy, uint data, IntPtr extra);
}
'@
[Win]::SetProcessDPIAware() | Out-Null
function Shot($name) {
  $screen = [System.Windows.Forms.Screen]::PrimaryScreen.Bounds
  $picture = New-Object System.Drawing.Bitmap $screen.Width, $screen.Height
  [System.Drawing.Graphics]::FromImage($picture).CopyFromScreen(0, 0, 0, 0, $picture.Size)
  $picture.Save("$PWD\$name.png")
}
function Click($x, $y) {
  [Win]::SetCursorPos($x, $y) | Out-Null; Start-Sleep -Milliseconds 300
  [Win]::mouse_event(2, 0, 0, 0, [IntPtr]::Zero); [Win]::mouse_event(4, 0, 0, 0, [IntPtr]::Zero)
}
function Check($what, $ok) { if ($ok) { "ok    $what" } else { "FAIL  $what"; $script:failed = $true } }

$failed = $false
$window = [IntPtr]::Zero; $view = [IntPtr]::Zero
for ($i = 0; $i -lt 60 -and $view -eq [IntPtr]::Zero; $i++) {
  Start-Sleep 1
  $window = [Win]::FindWindow('SakuyaDesktopWindow', 'Sakuya')
  if ($window -ne [IntPtr]::Zero) { $view = [Win]::FindWindowEx($window, [IntPtr]::Zero, 'Chrome_WidgetWin_0', $null) }
}
Check 'the window has a web view' ($view -ne [IntPtr]::Zero)
Start-Sleep 15
[Win]::MoveWindow($window, 40, 20, 900, 640, $true) | Out-Null
Start-Sleep 3
Shot window
$outer = New-Object Win+Rect; $inner = New-Object Win+Rect
[Win]::GetWindowRect($window, [ref]$outer) | Out-Null; [Win]::GetClientRect($window, [ref]$inner) | Out-Null
Check 'there is no title bar of the system' (($outer.Bottom - $outer.Top) - ($inner.Bottom - $inner.Top) -lt 15)

# The page's buttons, from the right: close, maximize, minimize, menu; 34 pixels each.
$right = $outer.Right - 8; $top = $outer.Top + 30
Click ($right - 128) $top; Start-Sleep 2; Shot window-menu; Click ($outer.Left + 300) ($outer.Top + 400); Start-Sleep 1

# Dragging the top bar, just left of the page's own buttons.
[Win]::SetCursorPos($outer.Left + 12, $outer.Top + 8) | Out-Null; Start-Sleep -Milliseconds 300
[Win]::mouse_event(2, 0, 0, 0, [IntPtr]::Zero)
for ($i = 1; $i -le 10; $i++) { Start-Sleep -Milliseconds 100; [Win]::SetCursorPos($outer.Left + 12 + 5 * $i, $outer.Top + 8 + 3 * $i) | Out-Null }
[Win]::mouse_event(4, 0, 0, 0, [IntPtr]::Zero); Start-Sleep 1
$moved = New-Object Win+Rect; [Win]::GetWindowRect($window, [ref]$moved) | Out-Null
"moved by $($moved.Left - $outer.Left), $($moved.Top - $outer.Top)"
Check 'dragging the top bar moves the window' ($moved.Left - $outer.Left -gt 15)

Click ($moved.Right - 8 - 60) ($moved.Top + 30); Start-Sleep 3
Check 'the maximize button maximizes' ([Win]::IsZoomed($window))
Shot window-maximized
[Win]::GetWindowRect($window, [ref]$moved) | Out-Null; [Win]::GetClientRect($window, [ref]$inner) | Out-Null
Click ($inner.Right - 26) 30; Start-Sleep 2
Check 'the close button hides the window' (-not [Win]::IsWindowVisible($window))
Get-Content "$env:USERPROFILE\.sakuya\desktop.log" -ErrorAction SilentlyContinue | Select-Object -Last 20
if ($failed) { exit 1 }
