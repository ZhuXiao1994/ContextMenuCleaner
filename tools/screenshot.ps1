# tools/screenshot.ps1 - launch ContextMenuCleaner, wait, and capture just its window
# to a PNG so the UI can be verified without a human looking at the screen.
#
# Usage: pwsh -File tools/screenshot.ps1 -Out build\shot.png [-WaitSeconds 3]

param(
    [string]$Exe = "$PSScriptRoot\..\build\ContextMenuCleaner.exe",
    [string]$Out = "$PSScriptRoot\..\build\shot.png",
    [int]$WaitSeconds = 3,
    [switch]$KeepRunning
)

$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Drawing
Add-Type -AssemblyName System.Windows.Forms

Add-Type @'
using System;
using System.Runtime.InteropServices;
public class Win {
    [StructLayout(LayoutKind.Sequential)] public struct RECT { public int Left, Top, Right, Bottom; }
    [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
    [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr h);
    [DllImport("user32.dll")] public static extern bool ShowWindow(IntPtr h, int cmd);
    [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr h);
}
'@

$proc = Start-Process -FilePath $Exe -PassThru
Start-Sleep -Seconds $WaitSeconds
$proc.Refresh()

if ($proc.MainWindowHandle -eq [IntPtr]::Zero) {
    Start-Sleep -Seconds 2
    $proc.Refresh()
}
if ($proc.MainWindowHandle -eq [IntPtr]::Zero) {
    throw "window not found (process may have exited); pid=$($proc.Id)"
}

$h = $proc.MainWindowHandle
[void][Win]::ShowWindow($h, 5)
[void][Win]::SetForegroundWindow($h)
Start-Sleep -Milliseconds 700

$r = New-Object Win+RECT
[void][Win]::GetWindowRect($h, [ref]$r)
$w = $r.Right - $r.Left
$hh = $r.Bottom - $r.Top
Write-Host "window rect: $($r.Left),$($r.Top) ${w}x${hh}"

$bmp = New-Object System.Drawing.Bitmap $w, $hh
$g = [System.Drawing.Graphics]::FromImage($bmp)
$g.CopyFromScreen($r.Left, $r.Top, 0, 0, $bmp.Size)
$dir = Split-Path $Out -Parent
if ($dir -and -not (Test-Path $dir)) { New-Item -ItemType Directory -Force -Path $dir | Out-Null }
$bmp.Save($Out, [System.Drawing.Imaging.ImageFormat]::Png)
$g.Dispose(); $bmp.Dispose()
Write-Host "saved: $Out"

if (-not $KeepRunning) { $proc.Kill() }
