# tools/verify-ui.ps1 - functional check of the live GUI without a human looking
# at it. Launches the app, inspects the real window/controls, drives the search
# box, pushes a target path in through WM_COPYDATA, and asserts the list reacts.
#
# Usage: pwsh -File tools/verify-ui.ps1

param(
    [string]$Exe = "$PSScriptRoot\..\build\RightKeyManager.exe",
    [int]$WaitSeconds = 3
)

$ErrorActionPreference = 'Stop'

Add-Type @'
using System;
using System.Collections.Generic;
using System.Runtime.InteropServices;
using System.Text;

public class Probe {
    public delegate bool EnumProc(IntPtr h, IntPtr p);
    [DllImport("user32.dll")] static extern bool EnumChildWindows(IntPtr parent, EnumProc cb, IntPtr p);
    [DllImport("user32.dll", CharSet=CharSet.Unicode)] static extern int GetClassName(IntPtr h, StringBuilder sb, int max);
    [DllImport("user32.dll", CharSet=CharSet.Unicode)] static extern int GetWindowText(IntPtr h, StringBuilder sb, int max);
    [DllImport("user32.dll")] static extern IntPtr SendMessage(IntPtr h, int msg, IntPtr wp, IntPtr lp);
    [DllImport("user32.dll", CharSet=CharSet.Unicode, EntryPoint="SendMessageW")]
    static extern IntPtr SendMessageStr(IntPtr h, int msg, IntPtr wp, string lp);
    [DllImport("user32.dll", CharSet=CharSet.Unicode, EntryPoint="SendMessageW")]
    static extern IntPtr SendMessageBuf(IntPtr h, int msg, IntPtr wp, StringBuilder lp);
    [DllImport("user32.dll")] static extern bool IsWindowVisible(IntPtr h);
    [DllImport("user32.dll")] static extern bool IsWindowEnabled(IntPtr h);
    [DllImport("user32.dll")] static extern bool PostMessage(IntPtr h, int m, IntPtr w, IntPtr l);
    [DllImport("user32.dll")] static extern bool EnumWindows(EnumProc cb, IntPtr p);
    [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
    [DllImport("user32.dll", EntryPoint="GetDlgCtrlID")] static extern int GetId(IntPtr h);
    [DllImport("user32.dll")] static extern int GetWindowLong(IntPtr h, int i);

    [StructLayout(LayoutKind.Sequential)]
    public struct RECT { public int Left, Top, Right, Bottom; }
    [DllImport("user32.dll")] static extern bool GetClientRect(IntPtr h, out RECT r);
    public static int ClientWidth(IntPtr h) { RECT r; GetClientRect(h, out r); return r.Right - r.Left; }

    [StructLayout(LayoutKind.Sequential)]
    public struct COPYDATASTRUCT { public IntPtr dwData; public int cbData; public IntPtr lpData; }
    [DllImport("user32.dll", CharSet=CharSet.Unicode, EntryPoint="SendMessageW")]
    static extern IntPtr SendMessageCD(IntPtr h, int msg, IntPtr wp, ref COPYDATASTRUCT lp);

    public const int WM_GETTEXT = 0x000D;
    public const int WM_SETTEXT = 0x000C;
    public const int WM_COPYDATA = 0x004A;
    public const int LVM_GETITEMCOUNT = 0x1004;
    public const int TVM_GETCOUNT = 0x1105;
    public const int RKM_CD_TARGET = 0x524B4D31;

    public class Info { public IntPtr H; public string Cls; public string Text; public int Id; public bool Visible; }

    public static List<Info> Children(IntPtr parent) {
        var list = new List<Info>();
        EnumChildWindows(parent, delegate(IntPtr h, IntPtr p) {
            var cls = new StringBuilder(256); GetClassName(h, cls, 256);
            var txt = new StringBuilder(512); GetWindowText(h, txt, 512);
            var i = new Info { H = h, Cls = cls.ToString(), Text = txt.ToString(),
                               Id = GetId(h), Visible = IsWindowVisible(h) };
            list.Add(i);
            return true;
        }, IntPtr.Zero);
        return list;
    }

    public static int Msg(IntPtr h, int m) { return (int)(long)SendMessage(h, m, IntPtr.Zero, IntPtr.Zero); }
    public static IntPtr MsgLP(IntPtr h, int m, IntPtr w, IntPtr l) { return SendMessage(h, m, w, l); }
    public static bool Visible(IntPtr h) { return IsWindowVisible(h); }
    public const int BM_GETCHECK = 0x00F0;
    public static void SetText(IntPtr h, string s) { SendMessageStr(h, WM_SETTEXT, IntPtr.Zero, s); }
    public static bool Enabled(IntPtr h) { return IsWindowEnabled(h); }

    // ---- timed calls: a probe must fail, never hang, if the app ever blocks --
    public const uint SMTO_ABORTIFHUNG = 2;
    [DllImport("user32.dll", SetLastError=true)]
    static extern IntPtr SendMessageTimeout(IntPtr h, int msg, IntPtr wp, IntPtr lp,
                                            uint flags, uint timeout, out IntPtr res);
    [DllImport("user32.dll", CharSet=CharSet.Unicode, EntryPoint="SendMessageTimeoutW")]
    static extern IntPtr SendMessageTimeoutBuf(IntPtr h, int msg, IntPtr wp, StringBuilder lp,
                                               uint flags, uint timeout, out IntPtr res);

    // True when the UI thread picks the message up within ms - i.e. it is running
    // its message loop instead of sitting in a blocking wait.
    public static bool Responds(IntPtr h, uint ms) {
        IntPtr r;
        return SendMessageTimeout(h, 0 /* WM_NULL */, IntPtr.Zero, IntPtr.Zero,
                                  SMTO_ABORTIFHUNG, ms, out r) != IntPtr.Zero;
    }
    // Returns null when the app did not answer in time (busy or hung).
    public static string TextTimed(IntPtr h, uint ms) {
        var sb = new StringBuilder(4096); IntPtr r;
        if (SendMessageTimeoutBuf(h, WM_GETTEXT, (IntPtr)4096, sb,
                                  SMTO_ABORTIFHUNG, ms, out r) == IntPtr.Zero) return null;
        return sb.ToString();
    }

    // GetWindowText cannot read a control owned by another process; WM_GETTEXT is marshalled.
    public static string Text(IntPtr h) { return TextTimed(h, 5000) ?? ""; }
    // WM_COPYDATA is marshalled by the OS, so this drives the target view from here.
    public static void SendTarget(IntPtr h, string path) {
        byte[] bytes = Encoding.Unicode.GetBytes(path + "\0");
        IntPtr p = Marshal.AllocHGlobal(bytes.Length);
        Marshal.Copy(bytes, 0, p, bytes.Length);
        var cd = new COPYDATASTRUCT { dwData = (IntPtr)RKM_CD_TARGET, cbData = bytes.Length, lpData = p };
        SendMessageCD(h, WM_COPYDATA, IntPtr.Zero, ref cd);
        Marshal.FreeHGlobal(p);
    }

    // Click a button by control id (WM_COMMAND), without blocking on the app.
    public static void ClickButton(IntPtr h, int id) { PostMessage(h, 0x0111, (IntPtr)id, IntPtr.Zero); }

    public const int GWL_STYLE = -16;
    public const int LVS_NOCOLUMNHEADER = 0x4000;
    public static int Style(IntPtr h) { return GetWindowLong(h, GWL_STYLE); }

    // Find the app's modal common dialog (#32770) - that is the file picker.
    public static IntPtr FindDialog(uint want) {
        IntPtr found = IntPtr.Zero;
        EnumWindows(delegate(IntPtr h, IntPtr p) {
            uint pid; GetWindowThreadProcessId(h, out pid);
            if (pid == want) {
                var c = new StringBuilder(64); GetClassName(h, c, 64);
                if (c.ToString() == "#32770") { found = h; return false; }
            }
            return true;
        }, IntPtr.Zero);
        return found;
    }
    public static string Title(IntPtr h) {
        var t = new StringBuilder(256); GetWindowText(h, t, 256); return t.ToString();
    }
    public static void CloseWindow(IntPtr h) { PostMessage(h, 0x0010 /* WM_CLOSE */, IntPtr.Zero, IntPtr.Zero); }
}
'@

# ListView messages that carry pointers are NOT marshalled across processes, and
# a blocking SendMessage(WM_LBUTTONDOWN) deadlocks because the ListView enters a
# modal drag loop - so post the mouse messages instead.
Add-Type @'
using System;
using System.Runtime.InteropServices;
public class Click {
    [DllImport("user32.dll")] static extern bool PostMessage(IntPtr h, int m, IntPtr w, IntPtr l);
    [DllImport("user32.dll")] public static extern bool IsWindow(IntPtr h);
    public static void Row(IntPtr h, int x, int y) {
        IntPtr lp = (IntPtr)((y << 16) | (x & 0xFFFF));
        PostMessage(h, 0x0201 /* WM_LBUTTONDOWN */, (IntPtr)1, lp);
        PostMessage(h, 0x0202 /* WM_LBUTTONUP */,   (IntPtr)0, lp);
    }
}
'@

$fail = 0
function Check([bool]$cond, [string]$label) {
    if ($cond) { Write-Host "  PASS  $label" -ForegroundColor Green }
    else       { Write-Host "  FAIL  $label" -ForegroundColor Red; $script:fail++ }
}

# The menu is built by worker processes in the background, so the probe has to
# wait for the app to leave the loading state instead of sleeping a fixed time.
# It returns as soon as the status bar stops saying 正在; a registry-only reload
# never says it, and the 3 s grace covers a click that has not been processed yet.
function Wait-Load([int]$timeoutSec = 120) {
    $sw = [Diagnostics.Stopwatch]::StartNew()
    $seen = $false
    while ($sw.Elapsed.TotalSeconds -lt $timeoutSec) {
        $s = [Probe]::TextTimed($statuslabel, 1500)
        if ($null -eq $s)      { $seen = $true }   # app busy answering: still loading
        elseif ($s -match '正在') { $seen = $true }
        elseif ($seen)         { return $true }
        elseif ($sw.Elapsed.TotalSeconds -gt 3) { return $true }
        Start-Sleep -Milliseconds 200
    }
    return $false
}

# Kill any leftover instance - including a menu worker a previous run left behind
# - and wait until it is really gone: killing a process that is still exiting
# throws, and that used to abort the whole probe. A process with no threads left
# is a kernel zombie the host still holds a handle to; it has no window and no
# code, so it is skipped rather than waited for.
for ($i = 0; $i -lt 40; $i++) {
    $left = @(Get-Process RightKeyManager -ErrorAction SilentlyContinue |
              Where-Object { $_.Threads.Count -gt 0 })
    if ($left.Count -eq 0) { break }
    foreach ($p in $left) { try { $p.Kill() } catch { } }
    Start-Sleep -Milliseconds 250
}
Start-Sleep -Milliseconds 500

# The mode is remembered in %LOCALAPPDATA%\RightKeyManager\ui.txt; drop it so the
# app always starts in 简单模式 and this probe stays deterministic.
$uiFile = Join-Path $env:LOCALAPPDATA 'RightKeyManager\ui.txt'
Remove-Item $uiFile -Force -ErrorAction SilentlyContinue

# off.txt holds the menu items the user switched off, and the app reads it once
# at start up. This probe switches items off as well, so park it *before* the app
# starts: the probe must not add to the user's list, and the user's own records
# (any of them can match this target) must not skew the row counts here.
$offFile = Join-Path $env:LOCALAPPDATA 'RightKeyManager\off.txt'
$offBak  = Join-Path $env:TEMP 'rkm-probe-off.bak'
Remove-Item $offBak -Force -ErrorAction SilentlyContinue
if (Test-Path $offFile) { Copy-Item $offFile $offBak -Force }
Remove-Item $offFile -Force -ErrorAction SilentlyContinue

$proc = Start-Process -FilePath $Exe -PassThru
Start-Sleep -Seconds $WaitSeconds
$proc.Refresh()
if ($proc.MainWindowHandle -eq [IntPtr]::Zero) { Start-Sleep -Seconds 2; $proc.Refresh() }
if ($proc.MainWindowHandle -eq [IntPtr]::Zero) { $proc.Kill(); throw "main window never appeared" }

$main = $proc.MainWindowHandle
Write-Host "main window title: $($proc.MainWindowTitle)"
$kids = [Probe]::Children($main)
Write-Host "child controls: $($kids.Count)"

$classes = $kids | ForEach-Object { $_.Cls }
Check ($classes -contains 'SysTreeView32') 'scope TreeView exists'
Check ($classes -contains 'SysListView32') 'entry ListView exists'
Check ($classes -contains 'Edit')          'Edit controls exist (search + detail)'
Check (($kids | Where-Object { $_.Cls -eq 'Button' }).Count -eq 13) '13 buttons exist (11 actions + 2 modes)'
Check ($classes -contains 'Static')        'status/static labels exist'

$tree = ($kids | Where-Object { $_.Cls -eq 'SysTreeView32' } | Select-Object -First 1).H
$list = ($kids | Where-Object { $_.Cls -eq 'SysListView32' } | Select-Object -First 1).H
$edits = $kids | Where-Object { $_.Cls -eq 'Edit' }
$search = ($edits | Where-Object { $_.Id -eq 1004 } | Select-Object -First 1).H
$detail = ($edits | Where-Object { $_.Id -eq 1003 } | Select-Object -First 1).H
$targetlabel = ($kids | Where-Object { $_.Id -eq 1007 } | Select-Object -First 1).H
$statuslabel = ($kids | Where-Object { $_.Id -eq 1005 } | Select-Object -First 1).H

function Btn([int]$index) {
    # IDC_BTN_BASE + enum index, as in src/ui.c
    $id = 1100 + $index
    return ($kids | Where-Object { $_.Cls -eq 'Button' -and $_.Id -eq $id } | Select-Object -First 1)
}
function BtnH([int]$index) { $b = Btn $index; return $b.H }
function Vis([int]$index) { return [Probe]::Visible((BtnH $index)) }
function Checked([int]$index) { return [Probe]::Msg((BtnH $index), [Probe]::BM_GETCHECK) }

$treeCount = [Probe]::Msg($tree, [Probe]::TVM_GETCOUNT)
$listCount = [Probe]::Msg($list, [Probe]::LVM_GETITEMCOUNT)
Write-Host "tree items: $treeCount   list rows: $listCount"
Check ($treeCount -ge 12) 'scope tree populated'
Check ($targetlabel -ne [IntPtr]::Zero -and $targetlabel -ne $null) 'target label control exists'

# ---- 简单模式 is the default: one thing to do, one view ------------------
Write-Host "simple mode: tree visible = $([Probe]::Visible($tree))"
Check (-not [Probe]::Visible($tree))        'simple mode hides the scope tree'
Check ($listCount -eq 0)                    'simple mode starts with nothing picked'
Check (-not (Vis 2))                        'simple mode hides the view toggle'
Check (-not (Vis 3))                        'simple mode hides 刷新'
Check (-not (Vis 7))                        'simple mode hides 删除'
Check (-not (Vis 8))                        'simple mode hides 备份'
Check (-not (Vis 10))                       'simple mode hides the classic-menu button'
Check ((Vis 4) -and (Vis 5) -and (Vis 6) -and (Vis 9)) 'simple mode keeps 禁用/启用/屏蔽/撤销'
Check ((Vis 0) -and (Vis 1))                'simple mode keeps both pickers'
Check ((Checked 11) -eq 1) '简单模式 button is checked by default'
Check ((Checked 12) -eq 0) '复杂模式 button is unchecked by default'
$dtxt0 = ([Probe]::Text($detail) -replace "`r`n", ' | ')
$stat0 = [Probe]::Text($statuslabel)
Write-Host "simple detail: $($dtxt0.Substring(0, [Math]::Min(90, $dtxt0.Length)))"
Check ($dtxt0 -match '简单模式') 'simple mode explains itself in the detail pane'
Check ($stat0 -match '简单模式') 'status bar reports simple mode'


# button labels
$btns = $kids | Where-Object { $_.Cls -eq 'Button' } | Sort-Object Id
$labels = ($btns | ForEach-Object { $_.Text }) -join ','
Write-Host "buttons: $labels"
Check ($labels -match '选择文件' -and $labels -match '选择文件夹') 'file/folder pick buttons present'
Check ($labels -match '视图') 'view toggle button present'
Check ($labels -match '刷新') 'refresh button labelled'
Check ($labels -match '禁用' -and $labels -match '启用') 'disable/enable buttons labelled'
Check ($labels -match '经典菜单') 'win11 classic-menu button present'
Check ($labels -match '简单模式' -and $labels -match '复杂模式') 'mode buttons labelled'

# the classic-menu button must only be live on Windows 11 (build >= 22000)
$build = [int](Get-ItemProperty 'HKLM:\SOFTWARE\Microsoft\Windows NT\CurrentVersion').CurrentBuildNumber
$classic = $btns | Where-Object { $_.Id -eq 1110 } | Select-Object -First 1   # IDC_BTN_BASE + BTN_CLASSIC
$wantEnabled = $build -ge 22000
Write-Host "windows build: $build  classic button enabled: $([Probe]::Enabled($classic.H))"
Check ([Probe]::Enabled($classic.H) -eq $wantEnabled) 'classic-menu button gated on the OS generation'

# ---- target mode: push a real file, then a real folder ------------------
# The menu is built by worker processes (menu dump, then handler attribution,
# retried past a crashing handler). The push must return immediately, the window
# must stay responsive, and the list must come back on its own when it is done.
$push = [Diagnostics.Stopwatch]::StartNew()
[Probe]::SendTarget($main, (Resolve-Path $Exe).Path)
$push.Stop()
Write-Host ("SendTarget returned in {0:N2}s" -f $push.Elapsed.TotalSeconds)
Check ($push.Elapsed.TotalSeconds -lt 3) 'pushing a target returns without waiting for the menu'

Start-Sleep -Milliseconds 700
$loadStat = [Probe]::TextTimed($statuslabel, 1000)
Write-Host "loading status: $($loadStat.Substring(0, [Math]::Min(140, $loadStat.Length)))"
Check ($loadStat -match '正在') 'a target starts a background load and says so'
Check (-not [Probe]::Visible($list)) 'the loading panel covers the list while the menu is built'
Check ([Probe]::Responds($main, 400)) 'the UI thread keeps answering while the menu is built'

$sw = [Diagnostics.Stopwatch]::StartNew()
$idle = Wait-Load 120
Write-Host ("background load took {0:N1}s (finished={1})" -f $sw.Elapsed.TotalSeconds, $idle)
Check $idle 'the background load finishes and clears the loading state'
Check ([Probe]::Visible($list)) 'the list is visible again once the load is done'

$fileRows = [Probe]::Msg($list, [Probe]::LVM_GETITEMCOUNT)
$tlabel = [Probe]::Text($targetlabel)
$dtxt = ([Probe]::Text($detail) -replace "`r`n", ' | ')
$stat = [Probe]::Text($statuslabel)
Write-Host "file target rows: $fileRows"
Write-Host "target label: $($tlabel.Substring(0, [Math]::Min(140, $tlabel.Length)))"
Write-Host "status: $($stat.Substring(0, [Math]::Min(140, $stat.Length)))"
Check ($fileRows -gt 0) 'file target populates the list'
Check ($tlabel -match 'RightKeyManager\.exe') 'target label shows the picked file'
Check ($tlabel -match '文件') 'target label reports the item kind'
Check ($dtxt -match '模拟菜单：') 'mock menu view is the default for a target'
Check ($stat -match '模拟菜单') 'status bar reports the mock menu'
Check (([Probe]::Style($list) -band [Probe]::LVS_NOCOLUMNHEADER) -ne 0) 'mock menu hides the column header'
Check (-not [Probe]::Visible($tree)) 'simple mode stays single-pane with a target loaded'

# drive the search box and confirm the virtual list reacts (needs rows)
[Probe]::SetText($search, 'zzz-no-such-entry-zzz')
Start-Sleep -Milliseconds 800
$filtered = [Probe]::Msg($list, [Probe]::LVM_GETITEMCOUNT)
Write-Host "rows after nonsense filter: $filtered"
Check ($filtered -eq 0) 'search filter narrows the list to zero'

[Probe]::SetText($search, '')
Start-Sleep -Milliseconds 800
$restored = [Probe]::Msg($list, [Probe]::LVM_GETITEMCOUNT)
Write-Host "rows after clearing filter: $restored"
Check ($restored -eq $fileRows) 'clearing the filter restores all rows'

# ---- the mock menu must look like a popup, not a full-width table ---------
$colW = [int][Probe]::MsgLP($list, 0x101D, [IntPtr]0, [IntPtr]0)   # LVM_GETCOLUMNWIDTH
$cliW = [Probe]::ClientWidth($list)
Write-Host "menu column width: $colW  list client width: $cliW"
Check ($colW -ge 200 -and $colW -le 480) 'menu column is a bounded popup width'
Check ($colW -lt $cliW - 40) 'menu column does not stretch across the window'

# ---- submenu contents: dumped, shown, and foldable ------------------------
# Ask the worker for the same menu the GUI is showing, so the check knows which
# row owns a submenu and how many rows are inside it.
$dump = Join-Path $env:TEMP "rkm-probe-menu.txt"
Remove-Item $dump -ErrorAction SilentlyContinue
$worker = Start-Process -FilePath $Exe -PassThru -Wait -NoNewWindow `
          -ArgumentList @('--menudump', $dump, (Resolve-Path $Exe).Path)
Start-Sleep -Milliseconds 400
$mlines = @(([IO.File]::ReadAllText($dump, [Text.Encoding]::Unicode) -split "`r`n") |
            Where-Object { $_ -match '^[IS]\|' })
$topRows = @($mlines | Where-Object { $_ -match '^I\|0\|' }).Count
$childRows = @($mlines | Where-Object { $_ -match '^[IS]\|1\|' }).Count
Write-Host "dumped rows: $($mlines.Count)  top-level: $topRows  submenu rows: $childRows"
Check ($childRows -gt 0) 'the shell menu really has submenu contents to show'
Check ($fileRows -eq $mlines.Count) 'the mock menu lists every row, submenu children included'
Check ($fileRows -gt $topRows) 'submenu contents are expanded by default'

# first top-level submenu row that has children
$subIdx = -1; $subKids = 0
for ($i = 0; $i -lt $mlines.Count; $i++) {
    if ($mlines[$i] -match '^I\|0\|(\d+)\|' -and ([int]$Matches[1] -band 4)) {
        $k = 0
        for ($j = $i + 1; $j -lt $mlines.Count; $j++) {
            if ($mlines[$j] -match '^[IS]\|0') { break }
            $k++
        }
        if ($k -gt 0) { $subIdx = $i; $subKids = $k; break }
    }
}
Write-Host "submenu row index: $subIdx  rows inside: $subKids"
Check ($subIdx -ge 0) 'found a submenu row with contents'

if ($subIdx -ge 0) {
    # LVM_GETITEMSPACING does not report the real row pitch, so calibrate it by
    # clicking: find the exact y where row 1 and row 2 start, and the difference
    # is the pitch. Doing it from real clicks keeps this correct under any DPI.
    # Row 0 must be at the top first, otherwise every probe y selects a later row
    # and the search has nothing to bracket.
    [void][Probe]::MsgLP($list, 0x1013, [IntPtr]0, [IntPtr]0)   # LVM_ENSUREVISIBLE row 0
    Start-Sleep -Milliseconds 400
    $top0 = [int][Probe]::Msg($list, 0x1027)                    # LVM_GETTOPINDEX
    Check ($top0 -eq 0) 'list is at the top before calibrating row geometry'

    function Select-AtY([IntPtr]$h, [int]$y) {
        [Click]::Row($h, 40, $y)
        Start-Sleep -Milliseconds 200
        return [int][Probe]::MsgLP($h, 0x100C, [IntPtr](-1), [IntPtr]1)
    }
    function FirstYOfRow([IntPtr]$h, [int]$row, [int]$lo, [int]$hi) {
        while ($hi - $lo -gt 1) {
            $mid = [int](($lo + $hi) / 2)
            if ((Select-AtY $h $mid) -le ($row - 1)) { $lo = $mid } else { $hi = $mid }
        }
        return $hi
    }
    $b1 = FirstYOfRow $list 1 1 200
    $b2 = FirstYOfRow $list 2 ($b1 + 1) ($b1 + 200)
    $cy = $b2 - $b1
    Write-Host "row 1 starts at y=$b1, row 2 at y=$b2, pitch=$cy"
    Write-Host ("calibration samples: " + (($b1, ($b1 + 1), ($b1 + $cy), ($b1 + 2 * $cy)) |
                 ForEach-Object { "y$_=>$(Select-AtY $list $_)" }) -join ' ')
    Check ($cy -ge 10 -and $cy -le 64) 'row pitch calibrated from real clicks'

    function Click-Row([int]$row) {
        # rows can sit below the visible area; LVM_ENSUREVISIBLE/GETTOPINDEX take
        # no pointers, so they are safe to use across processes.
        [void][Probe]::MsgLP($list, 0x1013, [IntPtr]$row, [IntPtr]0)
        Start-Sleep -Milliseconds 300
        $top = [int][Probe]::Msg($list, 0x1027)                    # LVM_GETTOPINDEX
        $y = $b1 + ($row - $top - 1) * $cy + [int]($cy / 2)
        [Click]::Row($list, 40, $y)
        Start-Sleep -Milliseconds 900
        return [int][Probe]::MsgLP($list, 0x100C, [IntPtr](-1), [IntPtr]1)
    }

    # a child row explains itself in the detail pane
    $sel = Click-Row ($subIdx + 1)
    Check ($sel -eq ($subIdx + 1)) 'clicked the submenu child row'
    $cdt = ([Probe]::Text($detail) -replace "`r`n", ' | ')
    Write-Host "child detail: $($cdt.Substring(0, [Math]::Min(160, $cdt.Length)))"
    Check ($cdt -match '子菜单项') 'a submenu child row explains where it comes from'

    # clicking the parent folds its contents away
    $sel = Click-Row $subIdx
    Check ($sel -eq $subIdx) 'clicked the submenu parent row'
    $folded = [Probe]::Msg($list, [Probe]::LVM_GETITEMCOUNT)
    Write-Host "rows after folding: $folded (expected $($fileRows - $subKids))"
    Check ($folded -eq ($fileRows - $subKids)) 'clicking a submenu row folds its contents'

    # and clicking it again brings them back
    $sel = Click-Row $subIdx
    $unfolded = [Probe]::Msg($list, [Probe]::LVM_GETITEMCOUNT)
    Write-Host "rows after unfolding: $unfolded"
    Check ($unfolded -eq $fileRows) 'clicking it again unfolds the contents'

    # ---- 禁用 must not reload: the row stays, greyed, ready to be re-enabled --
    # The probe registers its own verb (the same shape the headless self-test
    # uses), so nothing the user registered is touched.
    $progKey = 'HKCU:\Software\Classes\RkmUiProbe.ProgID'
    $verbKey = "$progKey\shell\RkmUiVerb"
    $extKey  = 'HKCU:\Software\Classes\.rkmprobe'
    $tmpFile = Join-Path $env:TEMP 'rkm-uiprobe.rkmprobe'
    Remove-Item $extKey, $progKey -Recurse -Force -ErrorAction SilentlyContinue
    New-Item -Path "$verbKey\command" -Force | Out-Null
    Set-ItemProperty -Path $verbKey -Name '(Default)' -Value '界面探测项'
    Set-ItemProperty -Path "$verbKey\command" -Name '(Default)' -Value 'cmd.exe /c echo hi'
    New-Item -Path $extKey -Force | Out-Null
    Set-ItemProperty -Path $extKey -Name '(Default)' -Value 'RkmUiProbe.ProgID'
    Set-Content -Path $tmpFile -Value 'probe' -Encoding ascii

    [Probe]::SendTarget($main, $tmpFile)
    [void](Wait-Load 120)
    $probeRows = [Probe]::Msg($list, [Probe]::LVM_GETITEMCOUNT)
    $stView = [Probe]::Text($statuslabel)
    Write-Host "probe target status: $($stView.Substring(0, [Math]::Min(120, $stView.Length)))"
    # Regression guard: replacing the target node moves the tree caret, and that
    # transient selection used to drop 简单模式 into the registry list.
    Check ($stView -match '模拟菜单') 'a second target in 简单模式 still opens the mock menu'

    $dump2 = Join-Path $env:TEMP 'rkm-probe-menu2.txt'
    Remove-Item $dump2 -ErrorAction SilentlyContinue
    [void](Start-Process -FilePath $Exe -PassThru -Wait -NoNewWindow `
                         -ArgumentList @('--menudump', $dump2, $tmpFile))
    $m2 = @(([IO.File]::ReadAllText($dump2, [Text.Encoding]::Unicode) -split "`r`n") |
            Where-Object { $_ -match '^[IS]\|' })
    $verbIdx = -1
    for ($i = 0; $i -lt $m2.Count; $i++) { if ($m2[$i] -match '界面探测项') { $verbIdx = $i; break } }
    Write-Host "probe verb at row $verbIdx of $($m2.Count) dump rows (list has $probeRows)"
    Check ($verbIdx -ge 0) 'the probe verb shows up in the real menu'
    Check ($probeRows -eq $m2.Count) 'the list matches the dump for the probe target'

    $sel = Click-Row $verbIdx
    Check ($sel -eq $verbIdx) 'clicked the probe verb row'
    $d0 = ([Probe]::Text($detail) -replace "`r`n", ' | ')
    Check ($d0 -match 'RkmUiVerb') 'the row is traced to our registry verb'

    $beforeRows = [Probe]::Msg($list, [Probe]::LVM_GETITEMCOUNT)
    # 禁用/启用 append to the user's undo journal; keep it exactly as it was.
    $journal = Join-Path $env:LOCALAPPDATA 'RightKeyManager\journal.txt'
    $journalBak = Join-Path $env:TEMP 'rkm-probe-journal.bak'
    if (Test-Path $journal) { Copy-Item $journal $journalBak -Force }
    [Probe]::ClickButton($main, 1104)              # IDC_BTN_BASE + BTN_DISABLE
    Start-Sleep -Milliseconds 1500
    $afterRows = [Probe]::Msg($list, [Probe]::LVM_GETITEMCOUNT)
    $stDis = [Probe]::Text($statuslabel)
    $d1 = ([Probe]::Text($detail) -replace "`r`n", ' | ')
    Write-Host "after 禁用: rows $beforeRows -> $afterRows"
    Write-Host "  status: $($stDis.Substring(0, [Math]::Min(130, $stDis.Length)))"
    Check ($afterRows -eq $beforeRows) '禁用 does not reload the menu (row count unchanged)'
    Check ([Probe]::Visible($list)) '禁用 leaves the list on screen'
    Check ($stDis -notmatch '正在') '禁用 does not start a reload'
    Check ($stDis -match '已禁用') 'the status bar reports the item as disabled'
    Check ($d1 -match '已禁用') 'the row stays selected and reports 已禁用'
    Check ($d1 -match '灰色') 'the detail pane explains the grey row'
    Check ((Get-ItemProperty -Path $verbKey -Name 'LegacyDisable' -ErrorAction SilentlyContinue) -ne $null) `
          'LegacyDisable really landed in the registry'

    # ---- the switched-off item must survive a reload ------------------------
    # The shell drops a disabled item from its menu, so after a reload its row
    # would be gone for good and the user could never switch it back on. The app
    # remembers where it sat (off.txt) and puts a grey row back in that place.
    $offTxt = if (Test-Path $offFile) { [IO.File]::ReadAllText($offFile, [Text.Encoding]::Unicode) } else { '' }
    Write-Host "off.txt: '$offTxt'"
    Check ($offTxt -match '界面探测项') 'the switched-off item is remembered on disk'
    Check ($offTxt -match 'RkmUiVerb')  'the record names the registry key it came from'

    # A restart is the strongest form of "load it again": nothing of the old list
    # survives, so the row can only come back from that file.
    $proc.Kill()
    Start-Sleep -Milliseconds 800
    $proc = Start-Process -FilePath $Exe -PassThru
    Start-Sleep -Seconds $WaitSeconds
    $proc.Refresh()
    $main = $proc.MainWindowHandle
    $kids = [Probe]::Children($main)
    $tree = ($kids | Where-Object { $_.Cls -eq 'SysTreeView32' } | Select-Object -First 1).H
    $list = ($kids | Where-Object { $_.Cls -eq 'SysListView32' } | Select-Object -First 1).H
    $edits = $kids | Where-Object { $_.Cls -eq 'Edit' }
    $search = ($edits | Where-Object { $_.Id -eq 1004 } | Select-Object -First 1).H
    $detail = ($edits | Where-Object { $_.Id -eq 1003 } | Select-Object -First 1).H
    $targetlabel = ($kids | Where-Object { $_.Id -eq 1007 } | Select-Object -First 1).H
    $statuslabel = ($kids | Where-Object { $_.Id -eq 1005 } | Select-Object -First 1).H
    Check ($main -ne [IntPtr]::Zero) 'the restarted app came back with a window'

    [Probe]::SendTarget($main, $tmpFile)           # point it at the same file
    Start-Sleep -Milliseconds 600
    [void](Wait-Load 180)
    $rowsRe = [Probe]::Msg($list, [Probe]::LVM_GETITEMCOUNT)
    $stRe = [Probe]::Text($statuslabel)
    Write-Host "after a restart: rows $rowsRe (the shell's menu has $($m2.Count))"
    Check ($rowsRe -eq $probeRows) 'after a restart the switched-off item is listed again'
    Check ($stRe -match '已关闭') 'the status bar counts the items this app switched off'

    # The shell's ordering varies run to run, so find the kept row by filtering
    # instead of assuming an index: only the kept row still carries its name.
    [Probe]::SetText($search, '界面探测项')
    Start-Sleep -Milliseconds 600
    Check (([Probe]::Msg($list, [Probe]::LVM_GETITEMCOUNT)) -eq 1) `
          'the switched-off item is the only row matching its name'
    $sel = Click-Row 0
    Check ($sel -eq 0) 'the remembered row is selectable'
    $dRe = ([Probe]::Text($detail) -replace "`r`n", ' | ')
    Write-Host "remembered row: $($dRe.Substring(0, [Math]::Min(150, $dRe.Length)))"
    Check ($dRe -match 'RkmUiVerb') 'the remembered row still points at our registry verb'
    Check ($dRe -match '已禁用') 'the remembered row is still marked 已禁用'
    Check ($dRe -match '不在真实菜单里') 'the detail pane says this row is not from the shell menu'

    # 撤销 also has to avoid the reload: it re-reads the registry and re-attaches
    # the rows to the new entries, keeping the list (and the selection) as it is.
    [Probe]::ClickButton($main, 1109)              # IDC_BTN_BASE + BTN_UNDO
    Start-Sleep -Milliseconds 1500
    $mb = [Probe]::FindDialog($proc.Id)
    if ($mb -ne [IntPtr]::Zero) { [Probe]::CloseWindow($mb); Start-Sleep -Milliseconds 1500 }
    $dU = ([Probe]::Text($detail) -replace "`r`n", ' | ')
    Write-Host "undo dialog: $mb  detail: $($dU.Substring(0, [Math]::Min(90, $dU.Length)))"
    Check ($mb -ne [IntPtr]::Zero) '撤销 reports what it undid'
    Check ($dU -match '状态: 启用') '撤销 restores the item without reloading the menu'
    Check ($dU -match '已经恢复') 'the detail pane explains the row is only waiting for a refresh'
    Check ((Get-ItemProperty -Path $verbKey -Name 'LegacyDisable' -ErrorAction SilentlyContinue) -eq $null) `
          '撤销 removed LegacyDisable again'
    [Probe]::SetText($search, '')
    Start-Sleep -Milliseconds 400
    $rowsU = [Probe]::Msg($list, [Probe]::LVM_GETITEMCOUNT)
    Check ($rowsU -eq $beforeRows) '撤销 keeps the list as it is'

    # 禁用 again, for the 启用 path: the row is still the kept one, so find it by
    # name again, switch it off and back on.
    [Probe]::SetText($search, '界面探测项')
    Start-Sleep -Milliseconds 500
    $sel = Click-Row 0
    [Probe]::ClickButton($main, 1104)              # IDC_BTN_BASE + BTN_DISABLE
    Start-Sleep -Milliseconds 1200
    [Probe]::ClickButton($main, 1105)              # IDC_BTN_BASE + BTN_ENABLE
    Start-Sleep -Milliseconds 1500
    $stEna = [Probe]::Text($statuslabel)
    $d2 = ([Probe]::Text($detail) -replace "`r`n", ' | ')
    Check ($stEna -match '已启用') 'the status bar reports the item as enabled again'
    Check ($d2 -notmatch '灰色') 'the grey note disappears after 启用'
    Check ($d2 -match '已经恢复') 'the detail pane explains the row is only waiting for a refresh'
    Check ((Get-ItemProperty -Path $verbKey -Name 'LegacyDisable' -ErrorAction SilentlyContinue) -eq $null) `
          'LegacyDisable is gone from the registry again'
    [Probe]::SetText($search, '')
    Start-Sleep -Milliseconds 400

    # and once the menu is read again the item is a real menu row once more: the
    # row the app added back must be replaced by the one the shell produces.
    [Probe]::SendTarget($main, $tmpFile)
    [void](Wait-Load 180)
    $rowsFin = [Probe]::Msg($list, [Probe]::LVM_GETITEMCOUNT)
    [Probe]::SetText($search, '界面探测项')
    Start-Sleep -Milliseconds 500
    $sel = Click-Row 0
    $dFin = ([Probe]::Text($detail) -replace "`r`n", ' | ')
    Write-Host "after re-enable + reload: rows $rowsFin, detail: $($dFin.Substring(0, [Math]::Min(90, $dFin.Length)))"
    Check ($rowsFin -eq $probeRows) 'the re-enabled item is a real menu row again (no duplicate)'
    Check ($dFin -match '状态: 启用') 'the row reads as enabled after the reload'
    Check ($dFin -notmatch '不在真实菜单里') 'the remembered row is gone once the shell lists the item'
    [Probe]::SetText($search, '')
    Start-Sleep -Milliseconds 300

    Remove-Item $extKey, $progKey -Recurse -Force -ErrorAction SilentlyContinue
    Remove-Item $tmpFile, $dump2 -Force -ErrorAction SilentlyContinue
    if (Test-Path $journalBak) { Copy-Item $journalBak $journal -Force; Remove-Item $journalBak -Force }
    # off.txt exactly as the user had it (or gone, if they had none)
    if (Test-Path $offBak) { Copy-Item $offBak $offFile -Force; Remove-Item $offBak -Force }
    else { Remove-Item $offFile -Force -ErrorAction SilentlyContinue }
}
Remove-Item $dump -ErrorAction SilentlyContinue

# ---- 复杂模式: everything comes back, and it starts on the registry list ---
[Probe]::ClickButton($main, 1112)      # IDC_BTN_BASE + BTN_MODE_COMPLEX
Start-Sleep -Milliseconds 3000
Write-Host "complex mode: tree visible = $([Probe]::Visible($tree))"
Check ([Probe]::Visible($tree))          'complex mode shows the scope tree'
Check (Vis 2)                            'complex mode shows the view toggle'
Check ((Vis 3) -and (Vis 7) -and (Vis 8) -and (Vis 10)) 'complex mode shows 刷新/删除/备份/经典菜单'
Check ((Checked 12) -eq 1) '复杂模式 button becomes checked'
Check ((Checked 11) -eq 0) '简单模式 button is unchecked'

$techRows = [Probe]::Msg($list, [Probe]::LVM_GETITEMCOUNT)
$dtxt2 = ([Probe]::Text($detail) -replace "`r`n", ' | ')
Write-Host "registry view rows: $techRows"
Check ($techRows -gt 0) 'complex mode lists registry entries'
Check ($dtxt2 -match '合并的注册表来源') 'registry view explains the merged sources'
Check (([Probe]::Style($list) -band [Probe]::LVS_NOCOLUMNHEADER) -eq 0) 'complex mode defaults to the registry list'

# and the view can still be switched inside complex mode
[Probe]::ClickButton($main, 1102)      # IDC_BTN_BASE + BTN_VIEW
[void](Wait-Load 120)
Check (([Probe]::Style($list) -band [Probe]::LVS_NOCOLUMNHEADER) -ne 0) 'view toggle still reaches the mock menu'

[Probe]::ClickButton($main, 1102)
[void](Wait-Load 60)
Check (([Probe]::Style($list) -band [Probe]::LVS_NOCOLUMNHEADER) -eq 0) 'view toggle goes back to the registry list'

$uiTxt = if (Test-Path $uiFile) { [IO.File]::ReadAllText($uiFile, [Text.Encoding]::Unicode) } else { '' }
Write-Host "ui.txt: '$uiTxt'"
Check ($uiTxt -match 'complex') 'the mode choice is remembered on disk'

[Probe]::SendTarget($main, $env:WINDIR)
[void](Wait-Load 120)
$dirRows = [Probe]::Msg($list, [Probe]::LVM_GETITEMCOUNT)
$tlabel2 = [Probe]::Text($targetlabel)
Write-Host "folder target rows: $dirRows"
Check ($dirRows -gt 0) 'folder target populates the list'
Check ($tlabel2 -match '文件夹') 'target label reports a folder'

# the picked target must show up as a selected child of the first root (已选目标).
# TVGN_ROOT=0, TVGN_PARENT=3, TVGN_CARET=9.
$root0 = [Probe]::MsgLP($tree, 0x110A, [IntPtr]0, [IntPtr]0)
$caret = [Probe]::MsgLP($tree, 0x110A, [IntPtr]9, [IntPtr]0)
$parent = [Probe]::MsgLP($tree, 0x110A, [IntPtr]3, $caret)
Check ($caret -ne [IntPtr]::Zero -and $parent -eq $root0) 'picked target is selected under 已选目标'

# The detail pane fills in on selection.
[Click]::Row($list, 40, 34)
Start-Sleep -Milliseconds 1200
Check ([Click]::IsWindow($list)) 'app survived the click (no crash)'
$dtxt = ([Probe]::Text($detail) -replace "`r`n", ' | ')
Write-Host "detail pane: $($dtxt.Substring(0, [Math]::Min(200, $dtxt.Length)))"
Check ($dtxt -match '路径:|菜单项:') 'detail pane describes the selected row'

# lazy loading: expanding the "文件类型" node must enumerate extensions on demand.
# Expand every root - only the extension node has a large child list, so this
# stays correct no matter how the tree is reordered.
# TVM_GETNEXTITEM passes an opaque item handle back to the same window, so it is
# safe across processes; TVGN_ROOT=0, TVGN_NEXT=1, TVM_EXPAND=0x1102, TVE_EXPAND=2.
$item = [Probe]::MsgLP($tree, 0x110A, [IntPtr]0, [IntPtr]0)
$roots = @()
while ($item -ne [IntPtr]::Zero -and $roots.Count -lt 40) {
    $roots += $item
    $item = [Probe]::MsgLP($tree, 0x110A, [IntPtr]1, $item)   # wParam=flag, lParam=item
}
Write-Host "root scope nodes: $($roots.Count)"
Check ($roots.Count -ge 12) 'all scope roots present'
$before = [Probe]::Msg($tree, [Probe]::TVM_GETCOUNT)
foreach ($r in $roots) { [void][Probe]::MsgLP($tree, 0x1102, [IntPtr]2, $r) }
Start-Sleep -Milliseconds 3000
$after = [Probe]::Msg($tree, [Probe]::TVM_GETCOUNT)
Write-Host "tree items before/after expanding every root: $before -> $after"
Check ($after -gt $before + 5) 'lazy extension list loads on expand'

# ---- the file picker must really open (hand-written COM vtable path) ----
# This is the last check on purpose: the dialog is modal, so it has to be closed
# before anything else could run.
[Probe]::ClickButton($main, 1100)      # IDC_BTN_BASE + BTN_PICKFILE
Start-Sleep -Seconds 4
$dlg = [Probe]::FindDialog($proc.Id)
$dtitle = if ($dlg -ne [IntPtr]::Zero) { [Probe]::Title($dlg) } else { '' }
Write-Host "picker dialog: $dlg  title: $dtitle"
Check ($dlg -ne [IntPtr]::Zero) 'file picker dialog opens'
Check ($dtitle -match '选择文件') 'picker dialog carries the right title'
if ($dlg -ne [IntPtr]::Zero) { [Probe]::CloseWindow($dlg); Start-Sleep -Seconds 2 }
$proc.Refresh()
Check (-not $proc.HasExited) 'app survives the picker'

# ---- the remembered mode must survive a restart, and 简单模式 must still work
[Probe]::ClickButton($main, 1111)      # back to 简单模式
Start-Sleep -Milliseconds 1500
Check (-not [Probe]::Visible($tree)) 'switching back to 简单模式 hides the tree again'
Check (Wait-Load 120) '简单模式 reloads the mock menu in the background'
Check (([Probe]::Style($list) -band [Probe]::LVS_NOCOLUMNHEADER) -ne 0) '简单模式 returns to the mock menu'
$uiTxt = if (Test-Path $uiFile) { [IO.File]::ReadAllText($uiFile, [Text.Encoding]::Unicode) } else { '' }
Check ($uiTxt -match 'simple') 'the simple-mode choice is remembered too'

[Probe]::ClickButton($main, 1112)
Start-Sleep -Milliseconds 2000
$proc.Kill()
Start-Sleep -Milliseconds 700
$proc = Start-Process -FilePath $Exe -PassThru
Start-Sleep -Seconds $WaitSeconds
$proc.Refresh()
$main = $proc.MainWindowHandle
$kids = [Probe]::Children($main)
$tree = ($kids | Where-Object { $_.Cls -eq 'SysTreeView32' } | Select-Object -First 1).H
Write-Host "restarted in complex mode: tree visible = $([Probe]::Visible($tree))"
Check ([Probe]::Visible($tree)) '复杂模式 is restored after a restart'

# leave the app the way a first-time user finds it
[Probe]::ClickButton($main, 1111)
Start-Sleep -Milliseconds 2000
Check (-not [Probe]::Visible($tree)) 'and it can go back to 简单模式'
$proc.Kill()

Write-Host ""
if ($fail) { Write-Host "$fail check(s) failed" -ForegroundColor Red; exit 1 }
Write-Host "all UI checks passed" -ForegroundColor Green
