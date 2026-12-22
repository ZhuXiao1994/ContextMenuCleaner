# tools/verify-ui.ps1 - functional check of the live GUI without a human looking
# at it. Launches the app, inspects the real window/controls, drives the search
# box, pushes a target path in through WM_COPYDATA, and asserts the list reacts.
#
# Usage: pwsh -File tools/verify-ui.ps1

param(
    [string]$Exe = "$PSScriptRoot\..\build\ContextMenuCleaner.exe",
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
    [DllImport("user32.dll")] static extern bool GetWindowRect(IntPtr h, out RECT r);
    // Centre of the window in screen coordinates.
    public static int[] Center(IntPtr h) {
        RECT r; GetWindowRect(h, out r);
        return new int[] { (r.Left + r.Right) / 2, (r.Top + r.Bottom) / 2 };
    }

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
    public static IntPtr FindDialog(uint want) { return FindByClass(want, "#32770"); }

    // The settings sheet is a hand-made window (class RkmSettings), not a
    // message box - looking only for #32770 silently misses it.
    public static IntPtr FindByClass(uint want, string cls) {
        IntPtr found = IntPtr.Zero;
        EnumWindows(delegate(IntPtr h, IntPtr p) {
            uint pid; GetWindowThreadProcessId(h, out pid);
            if (pid == want) {
                var c = new StringBuilder(64); GetClassName(h, c, 64);
                if (c.ToString() == cls) { found = h; return false; }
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

# Cleanup helper. A path that is already gone is not an error - and on a machine
# with a delete guard, Remove-Item on a missing path can abort the whole probe.
function Remove-IfExists([string[]]$paths) {
    foreach ($p in $paths) {
        if ($p -and (Test-Path -LiteralPath $p)) {
            Remove-Item -LiteralPath $p -Recurse -Force -ErrorAction SilentlyContinue
        }
    }
}

# A dialog appears only once the app gets around to it - and right after a tree
# expansion it may be busy for a while. Poll instead of guessing a sleep.
function Wait-Dialog([int]$timeoutSec = 15) {
    $sw = [Diagnostics.Stopwatch]::StartNew()
    while ($sw.Elapsed.TotalSeconds -lt $timeoutSec) {
        $d = [Probe]::FindDialog($proc.Id)
        if ($d -ne [IntPtr]::Zero) { return $d }
        Start-Sleep -Milliseconds 250
    }
    return [IntPtr]::Zero
}

# The body of a message box lives in its Static children.
function DialogText([IntPtr]$h) {
    if ($h -eq [IntPtr]::Zero) { return '' }
    $st = [Probe]::Children($h) | Where-Object { $_.Cls -eq 'Static' }
    if (-not $st) { return '' }
    return ($st | ForEach-Object { $_.Text }) -join ' '
}

# The settings sheet is a hand-made window (class RkmSettings), not a message box.
function Wait-Settings([int]$timeoutSec = 20) {
    $sw = [Diagnostics.Stopwatch]::StartNew()
    while ($sw.Elapsed.TotalSeconds -lt $timeoutSec) {
        $d = [Probe]::FindByClass($proc.Id, 'RkmSettings')
        if ($d -ne [IntPtr]::Zero) { return $d }
        Start-Sleep -Milliseconds 250
    }
    return [IntPtr]::Zero
}

# Wait until a dialog that was just dismissed is really gone - otherwise the next
# lookup can hand back the same window and the assertions read stale text.
function Wait-Gone([IntPtr]$h, [int]$timeoutSec = 15) {
    $sw = [Diagnostics.Stopwatch]::StartNew()
    while ($sw.Elapsed.TotalSeconds -lt $timeoutSec) {
        if (-not [Click]::IsWindow($h)) { return $true }
        Start-Sleep -Milliseconds 200
    }
    return $false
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
    $left = @(Get-Process ContextMenuCleaner -ErrorAction SilentlyContinue |
              Where-Object { $_.Threads.Count -gt 0 })
    if ($left.Count -eq 0) { break }
    foreach ($p in $left) { try { $p.Kill() } catch { } }
    Start-Sleep -Milliseconds 250
}
Start-Sleep -Milliseconds 500

# The mode is remembered in %LOCALAPPDATA%\RightKeyManager\ui.txt; drop it so the
# app always starts in 简单模式 and this probe stays deterministic.
$uiFile = Join-Path $env:LOCALAPPDATA 'RightKeyManager\ui.txt'
Remove-IfExists $uiFile

# off.txt holds the menu items the user switched off, and the app reads it once
# at start up. This probe switches items off as well, so park it *before* the app
# starts: the probe must not add to the user's list, and the user's own records
# (any of them can match this target) must not skew the row counts here.
$offFile = Join-Path $env:LOCALAPPDATA 'RightKeyManager\off.txt'
$offBak  = Join-Path $env:TEMP 'rkm-probe-off.bak'
Remove-IfExists $offBak
if (Test-Path $offFile) { Copy-Item $offFile $offBak -Force }
Remove-IfExists $offFile

$proc = Start-Process -FilePath $Exe -ArgumentList '--advanced' -NoNewWindow -PassThru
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
Check (($kids | Where-Object { $_.Cls -eq 'Button' -and $_.Id -lt 1200 }).Count -eq 16) '16 buttons exist (14 actions + 2 modes)'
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
Check ((Vis 2))                             'simple mode keeps the view toggle'
Check (-not (Vis 3))                        'simple mode hides 刷新'
Check (-not (Vis 7))                        'simple mode hides 删除'
Check (-not (Vis 8))                        'simple mode hides 备份'
Check (-not (Vis 10))                       'simple mode hides the classic-menu button'
Check ((Vis 15))                            'simple mode keeps 清理打开方式 (open-with rows are visible here too)'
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
Check ($labels -match '取消屏蔽') 'unblock button labelled'
Check ($labels -match '添加项') 'add-item button labelled'
Check ($labels -match '清理打开方式') 'clean-up button labelled'
Check (-not [Probe]::Enabled((BtnH 15))) '清理 is disabled with nothing dead selected'
Check ($labels -notmatch '备注') 'no 备注 toolbar button any more (it lives in the menu bar)'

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
Check ($tlabel -match 'ContextMenuCleaner\.exe') 'target label shows the picked file'
Check ($tlabel -match '文件') 'target label reports the item kind'
Check ($dtxt -match '模拟菜单：') 'mock menu view is the default for a target'
Check ($stat -match '模拟菜单') 'status bar reports the mock menu'
[Probe]::ClickButton($main, 2005)
for ($i = 0; $i -lt 40 -and [Probe]::Text($detail) -notmatch '以下仅为注册记录'; $i++) {
    Start-Sleep -Milliseconds 50
}
Check ([Probe]::Text($detail) -match '以下仅为注册记录') 'association report appears in detail pane'
Check ([Probe]::Msg($list, [Probe]::LVM_GETITEMCOUNT) -eq $fileRows) 'diagnosis keeps menu rows'
[Probe]::ClickButton($main, 2006)
for ($i = 0; $i -lt 40; $i++) {
    $lookup = [Probe]::FindDialog($proc.Id)
    if ($lookup -ne [IntPtr]::Zero) { break }
    Start-Sleep -Milliseconds 50
}
Check ($lookup -ne [IntPtr]::Zero) 'association lookup accepts an uninstalled executable name'
if ($lookup -ne [IntPtr]::Zero) {
    $inputBox = ([Probe]::Children($lookup) | Where-Object Id -eq 311).H
    [Probe]::SetText($inputBox, 'RkmMissingFixture.exe')
    [Probe]::ClickButton($lookup, 1)
    for ($i = 0; $i -lt 200 -and [Probe]::Text($detail) -notmatch 'RkmMissingFixture'; $i++) {
        Start-Sleep -Milliseconds 100
    }
    Check ([Probe]::Text($detail) -match 'RkmMissingFixture') 'association lookup returns a report'
    Check ([Probe]::Text($detail) -match '菜单注册与打开命令|Menu registrations and open commands') 'app inventory shows menu registrations'
}
# 只预览并取消，不提交任何清理。局部作用域避免覆盖主列表句柄。
& {
& {
[Probe]::ClickButton($main,2010)
for($i=0;$i -lt 300;$i++){
 Start-Sleep -Milliseconds 100
 if($i -eq 3){Check ([Probe]::Responds($main,500)) 'catalog scans in background'}
 $browser=[Probe]::FindDialog($proc.Id)
 if($browser -ne [IntPtr]::Zero -and [Probe]::Visible($browser) -and
    ([Probe]::Children($browser) | Where-Object Id -eq 355)){break}
}
$sourceControls=[Probe]::Children($browser)
function Get-CatalogControl($id){($sourceControls | Where-Object Id -eq $id).H}
$sourceList=Get-CatalogControl 355
$keyword=Get-CatalogControl 351
$kind=Get-CatalogControl 352
$open=Get-CatalogControl 1
$all=[Probe]::Msg($sourceList,0x018B)
Check ($all -gt 0) 'catalog contains sources'
[Probe]::SetText($keyword,'RKM_NoSuchSource_947200')
Check (([Probe]::Msg($sourceList,0x018B) -eq 0) -and ![Probe]::Enabled($open)) 'empty result disables management'
[Probe]::SetText($keyword,'')
[void][Probe]::MsgLP($kind,0x014e,[IntPtr]5,[IntPtr]0)
[void][Probe]::MsgLP($browser,0x111,[IntPtr](65536+352),$kind)
Check (![Probe]::Enabled($open)) 'read-only components cannot enter manager'
[void][Probe]::MsgLP($kind,0x014e,[IntPtr]0,[IntPtr]0)
[void][Probe]::MsgLP($browser,0x111,[IntPtr](65536+352),$kind)
Check ([Probe]::Msg($sourceList,0x018B) -eq $all) 'all sources restored'

[Probe]::ClickButton($browser,2)
Start-Sleep -Milliseconds 350
Check ([Probe]::Enabled($main)) 'catalog closes without changes'
[Probe]::ClickButton($main,2011)
for($i=0;$i -lt 300;$i++){
 Start-Sleep -Milliseconds 100
 if($i -eq 3){Check ([Probe]::Responds($main,500)) 'watch scans in background'}
 $browser=[Probe]::FindDialog($proc.Id)
 if($browser -ne [IntPtr]::Zero -and [Probe]::Visible($browser) -and
    ([Probe]::Children($browser) | Where-Object Id -eq 355)){break}
}
$sourceControls=[Probe]::Children($browser)
function Get-CatalogControl($id){($sourceControls | Where-Object Id -eq $id).H}
Check ([Probe]::Visible((Get-CatalogControl 358))) 'baseline save visible'
Check ([Probe]::Enabled((Get-CatalogControl 358))) 'nonempty scan enables save'
Check ([Probe]::Text((Get-CatalogControl 357)).Length -gt 0) 'watch status shown'
[Probe]::ClickButton($browser,2)
Start-Sleep -Milliseconds 350
Check ([Probe]::Enabled($main)) 'watch closes without saving'
[Probe]::ClickButton($main,2012)
[Probe]::ClickButton($main,2012)
for($i=0;$i -lt 600;$i++){
 Start-Sleep -Milliseconds 100
 if($i -eq 3){Check ([Probe]::Responds($main,500)) 'health scans in background'}
 $browser=[Probe]::FindDialog($proc.Id)
 if($browser -ne [IntPtr]::Zero -and [Probe]::Visible($browser) -and
    ([Probe]::Children($browser) | Where-Object Id -eq 355)){break}
}
$sourceControls=[Probe]::Children($browser)
function Get-CatalogControl($id){($sourceControls | Where-Object Id -eq $id).H}
Check (![Probe]::Visible((Get-CatalogControl 358))) 'health cannot save baselines'
Check ([Probe]::Visible((Get-CatalogControl 359))) 'repair guide available in health check'
Check ([Probe]::Msg((Get-CatalogControl 352),0x0146) -eq 4) 'four health filter choices'
Check ([Probe]::Text($statuslabel) -notmatch '正在扫描|正在体检|正在检查|Scanning|Checking|current scan') 'health results clear busy status after repeated click'
[Probe]::SetText((Get-CatalogControl 351),'RKM_Impossible_45092')
Check (![Probe]::Enabled((Get-CatalogControl 1))) 'no association action for empty selection'
Check (![Probe]::Enabled((Get-CatalogControl 359))) 'no repair for empty selection'
[Probe]::SetText((Get-CatalogControl 351),'')
if ([Probe]::Enabled((Get-CatalogControl 1))) {
    [Probe]::ClickButton($browser,1)
    $reportBox=$null
    for($i=0;$i -lt 300;$i++) {
        Start-Sleep -Milliseconds 100
        $reportWin=[Probe]::FindDialog($proc.Id)
        if ($reportWin -eq [IntPtr]::Zero) {continue}
        $reportBox=([Probe]::Children($reportWin) | Where-Object Id -eq 370).H
        if ($reportBox) {break}
    }
    Check ($null -ne $reportBox) 'association report opens in a dedicated window'
    Check ([Probe]::Text($reportBox).Length -gt 0) 'association report contains text'
    Check ([Probe]::Text($statuslabel) -match '已完成|report ready') 'diagnostic completion replaces scan status'
    [Probe]::ClickButton($reportWin,2)
} else {
    [Probe]::ClickButton($browser,2)
}
Start-Sleep -Milliseconds 350
Check ([Probe]::Enabled($main)) 'health closes without changes'


}
[Probe]::ClickButton($main,2009)
Start-Sleep -Milliseconds 400
$d=[Probe]::FindDialog($proc.Id)
$edit=([Probe]::Children($d) | Where-Object Id -eq 311).H
Check ($null -ne $edit) 'app manager accepts executable'
[Probe]::SetText($edit,'Notepad--.exe')
[Probe]::ClickButton($d,1)
for($i=0;$i -lt 300;$i++){
 Start-Sleep -Milliseconds 100
 if($i -eq 4){Check ([Probe]::Responds($main,500)) 'app manager lookup runs asynchronously'}
 $mgr=[Probe]::FindDialog($proc.Id)
 if($mgr -ne [IntPtr]::Zero -and $mgr -ne $d -and [Probe]::Visible($mgr) -and
    ([Probe]::Children($mgr) | Where-Object Id -eq 332)){break}
 $mgr=[IntPtr]::Zero
}
if ($mgr -eq [IntPtr]::Zero) { throw "App manager timed out" }
Check ($mgr -ne [IntPtr]::Zero) 'app manager opens'
$children=[Probe]::Children($mgr)
function Get-ManagerControl($id){($children | Where-Object Id -eq $id).H}
Check ([Probe]::Text((Get-ManagerControl 332)) -match 'Notepad--') 'app report is available'
Check ([Probe]::Text((Get-ManagerControl 336)).Length -gt 0) 'default app guidance'
Check ($null -ne (Get-ManagerControl 334)) 'settings feedback area'
Check ($null -ne (Get-ManagerControl 339)) 'manual rescan available'
if([Probe]::Enabled((Get-ManagerControl 338))){
 [Probe]::ClickButton($mgr,338)
 Start-Sleep -Milliseconds 400
 $review=[Probe]::FindDialog($proc.Id)
 $body=([Probe]::Children($review) | Where-Object Id -eq 313).H
 Check ([Probe]::Text($body) -match 'OpenWithProgids' -and [Probe]::Text($body) -match '_auto_file') 'paired references preview'
 [Probe]::ClickButton($review,2)
 Start-Sleep -Milliseconds 250
 Check ([Probe]::Enabled($mgr)) 'cancel association cleanup'
}
$menuButton=Get-ManagerControl 335
Check ($null -ne $menuButton) 'menu controls available'
if([Probe]::Enabled($menuButton)){
 [Probe]::ClickButton($mgr,335)
 Start-Sleep -Milliseconds 400
 $switch=[Probe]::FindDialog($proc.Id)
 $switchKids=[Probe]::Children($switch)
 $switchList=($switchKids | Where-Object Id -eq 341).H
 $switchDetail=($switchKids | Where-Object Id -eq 342).H
 $count=[Probe]::Msg($switchList,0x018B)
 Check ($count -gt 0) 'switchable menu rows'
 Write-Host "menu count $count"
 $source=[Probe]::Text($switchDetail)
 Check ($source -match 'Notepad--') 'menu source displayed'
 [Probe]::ClickButton($switch,343)
 Start-Sleep -Milliseconds 350
 $confirm=[Probe]::FindDialog($proc.Id)
 if($confirm -eq $switch -or $confirm -eq [IntPtr]::Zero){throw 'confirmation missing'}
 [Probe]::ClickButton($confirm,7)
 Start-Sleep -Milliseconds 350
 Check ([Probe]::Enabled($switch)) 'declining leaves switch dialog open'
 [Probe]::ClickButton($switch,2)
 Start-Sleep -Milliseconds 250
 Check ([Probe]::Enabled($mgr)) 'close menu controls'
}

foreach($id in @(322,327)){
 $list=Get-ManagerControl $id
 $n=[Probe]::Msg($list,[Probe]::LVM_GETITEMCOUNT)
 Write-Host "group $id rows $n"
 $review=Get-ManagerControl ($id+3)
 Check (-not [Probe]::Enabled($review)) 'starts unchecked'
 if(!$n){continue}
 [Probe]::ClickButton($mgr,($id+1))
 Start-Sleep -Milliseconds 250
 Check ([Probe]::Enabled($review)) 'select all enables preview'
 [Probe]::ClickButton($mgr,($id+3))
 Start-Sleep -Milliseconds 400
 $preview=[Probe]::FindDialog($proc.Id)
 $body=([Probe]::Children($preview) | Where-Object Id -eq 313).H
 Check ($null -ne $body) 'review opens'
 $text=[Probe]::Text($body)
 Check ($text -match 'Notepad--') 'review shows matched items'
 [Probe]::ClickButton($preview,2)
 Start-Sleep -Milliseconds 300
 Check ([Probe]::Enabled($mgr)) 'cancel returns to manager'
 [Probe]::ClickButton($mgr,($id+2))
 Start-Sleep -Milliseconds 200
 Check (-not [Probe]::Enabled($review)) 'deselect disables preview'
}
[Probe]::ClickButton($mgr,2)
Start-Sleep -Milliseconds 300
Check ([Probe]::Enabled($main)) 'manager closes'
}
[Probe]::ClickButton($main, 2008)
for ($i = 0; $i -lt 40; $i++) {
    $historyDialog = [Probe]::FindDialog($proc.Id)
    if ($historyDialog -ne [IntPtr]::Zero) { break }
    Start-Sleep -Milliseconds 50
}
Check ($historyDialog -ne [IntPtr]::Zero) 'history review opens a filename prompt'
if ($historyDialog -ne [IntPtr]::Zero) {
    [Probe]::ClickButton($historyDialog, 2)
    Start-Sleep -Milliseconds 250
    Check ([Probe]::FindDialog($proc.Id) -eq [IntPtr]::Zero) 'history prompt cancels without cleaning'
}
[Probe]::ClickButton($main, 2007)
Start-Sleep -Milliseconds 400
Check ([Probe]::Responds($main, 500)) 'menu comparison runs asynchronously'
Check (Wait-Load 120) 'comparison worker finished'
Check ([Probe]::Text($detail) -match '菜单复核|Menu comparison') 'comparison reports the menu delta'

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
Remove-IfExists $dump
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
    Remove-IfExists @($extKey, $progKey)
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
    Remove-IfExists $dump2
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

    # ---- the view toggle works in 简单模式 too ------------------------------
    [Probe]::ClickButton($main, 1102)              # IDC_BTN_BASE + BTN_VIEW
    Start-Sleep -Milliseconds 800
    Check (([Probe]::Style($list) -band [Probe]::LVS_NOCOLUMNHEADER) -eq 0) '简单模式 can switch to the registry list'
    [Probe]::ClickButton($main, 1102)
    [void](Wait-Load 120)
    Check (([Probe]::Style($list) -band [Probe]::LVS_NOCOLUMNHEADER) -ne 0) 'and back to the mock menu'
    $sel = Click-Row $verbIdx
    Check ($sel -eq $verbIdx) 're-selected the probe verb row after the view toggle'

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
    $proc = Start-Process -FilePath $Exe -ArgumentList '--advanced' -NoNewWindow -PassThru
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
    Write-Host "after undo: rows $rowsU (before $beforeRows)"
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

    Remove-IfExists @($extKey, $progKey)
    Remove-IfExists @($tmpFile, $dump2)
    if (Test-Path $journalBak) { Copy-Item $journalBak $journal -Force; Remove-Item $journalBak -Force }
    # off.txt exactly as the user had it (or gone, if they had none)
    if (Test-Path $offBak) { Copy-Item $offBak $offFile -Force; Remove-Item $offBak -Force }
    else { Remove-IfExists $offFile }
}
Remove-IfExists $dump

# ---- 复杂模式: everything comes back, and it starts on the registry list ---
[Probe]::ClickButton($main, 1112)      # IDC_BTN_BASE + BTN_MODE_COMPLEX
Start-Sleep -Milliseconds 3000
Write-Host "complex mode: tree visible = $([Probe]::Visible($tree))"
Check ([Probe]::Visible($tree))          'complex mode shows the scope tree'
Check (Vis 2)                            'complex mode shows the view toggle'
Check ((Vis 3) -and (Vis 7) -and (Vis 8) -and (Vis 10)) 'complex mode shows 刷新/删除/备份/经典菜单'
Check (Vis 15)                           'complex mode shows 清理打开方式'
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

# lazy loading: expanding the "文件类型" node must enumerate extensions on demand
# and must NOT duplicate extensions when collapsed and re-expanded.
$item = [Probe]::MsgLP($tree, 0x110A, [IntPtr]0, [IntPtr]0)
$roots = @()
while ($item -ne [IntPtr]::Zero -and $roots.Count -lt 40) {
    $roots += $item
    $item = [Probe]::MsgLP($tree, 0x110A, [IntPtr]1, $item)   # wParam=flag, lParam=item
}
Write-Host "root scope nodes: $($roots.Count)"
Check ($roots.Count -ge 15) 'all scope roots present (including MSIX/ShellNew/SendTo)'
$before = [Probe]::Msg($tree, [Probe]::TVM_GETCOUNT)
foreach ($r in $roots) { [void][Probe]::MsgLP($tree, 0x1102, [IntPtr]2, $r) }
Start-Sleep -Milliseconds 3000
$after = [Probe]::Msg($tree, [Probe]::TVM_GETCOUNT)
Write-Host "tree items before/after expanding every root: $before -> $after"
Check ($after -gt $before + 5) 'lazy extension list loads on expand'
# Collapse and re-expand all roots: count must remain identical (no duplicates).
foreach ($r in $roots) { [void][Probe]::MsgLP($tree, 0x1102, [IntPtr]1, $r) }
Start-Sleep -Milliseconds 300
foreach ($r in $roots) { [void][Probe]::MsgLP($tree, 0x1102, [IntPtr]2, $r) }
Start-Sleep -Milliseconds 500
$after2 = [Probe]::Msg($tree, [Probe]::TVM_GETCOUNT)
Check ($after2 -eq $after) 're-expanding file types does not duplicate extension nodes'

# ---- 设置 > 语言 must open centred, not glued to the top-left corner -----
# Modal as well, so it is closed before the next probe runs. The command is
# posted, not sent: the handler opens a modal dialog, and a blocking send would
# return only once that dialog closes - which the probe itself has to do.
[Probe]::ClickButton($main, 2002)      # WM_COMMAND, IDM_SETTINGS
$sdlg = Wait-Settings 20
Write-Host "settings dialog: $sdlg  title: $([Probe]::Title($sdlg))"
Check ($sdlg -ne [IntPtr]::Zero) '设置 > 语言 opens the settings dialog'
if ($sdlg -ne [IntPtr]::Zero) {
    $mc = [Probe]::Center($main)
    $dc = [Probe]::Center($sdlg)
    Write-Host "main centre: $($mc[0]),$($mc[1])   dialog centre: $($dc[0]),$($dc[1])"
    Check ((!($dc[0] -eq 0 -and $dc[1] -eq 0)) -and
           ([Math]::Abs($dc[0] - $mc[0]) -lt 60) -and
           ([Math]::Abs($dc[1] - $mc[1]) -lt 60)) 'settings dialog is centred on the main window'
    [Probe]::CloseWindow($sdlg); Start-Sleep -Seconds 2
}
$proc.Refresh()
Check (-not $proc.HasExited) 'app survives the settings dialog'

# ---- the file picker must really open (hand-written COM vtable path) ----
# The modal dialogs below have to be closed before anything else can run.
[Probe]::ClickButton($main, 1100)      # IDC_BTN_BASE + BTN_PICKFILE
$dlg = Wait-Dialog 20
$dtitle = if ($dlg -ne [IntPtr]::Zero) { [Probe]::Title($dlg) } else { '' }
Write-Host "picker dialog: $dlg  title: $dtitle"
Check ($dlg -ne [IntPtr]::Zero) 'file picker dialog opens'
Check ($dtitle -match '选择文件') 'picker dialog carries the right title'
if ($dlg -ne [IntPtr]::Zero) { [Probe]::CloseWindow($dlg); Start-Sleep -Seconds 2 }
$proc.Refresh()
Check (-not $proc.HasExited) 'app survives the picker'

# ---- the 备注 menu item must open the explainer dialog -------------------
# Also modal, so it is closed right after being inspected. Posted, not sent -
# same reason as the settings dialog above.
[Probe]::ClickButton($main, 2001)      # WM_COMMAND, IDM_NOTE_ABOUT
$ndlg = Wait-Dialog 20
$ntitle = if ($ndlg -ne [IntPtr]::Zero) { [Probe]::Title($ndlg) } else { '' }
$nbody = DialogText $ndlg
Write-Host "note dialog: $ndlg  title: $ntitle  body: $nbody"
Check ($ndlg -ne [IntPtr]::Zero) 'note button opens a dialog'
Check ($ntitle -match '关于本程序') 'note dialog carries the right title'
Check ($nbody -match '禁用' -and $nbody -match '屏蔽') 'note dialog explains 禁用 vs 屏蔽'
if ($ndlg -ne [IntPtr]::Zero) { [Probe]::CloseWindow($ndlg); Start-Sleep -Seconds 2 }
$proc.Refresh()
Check (-not $proc.HasExited) 'app survives the note dialog'

# ---- 清理打开方式: a dead "open with" entry can be cleaned up, then undone ----
# An uninstalled program leaves its name in the extension's "open with" history
# and an Applications\<exe> registration pointing at a file that no longer
# exists. Those rows are not menu verbs, so 禁用/屏蔽/删除 are all grey; this is
# the only action that can remove them, and one 撤销 must put all of it back.
$ghostExt  = '.rkmowghost'
$ghostRoot = "HKCU:\Software\Microsoft\Windows\CurrentVersion\Explorer\FileExts\$ghostExt"
$ghostOW   = "$ghostRoot\OpenWithList"
$ghostApp  = 'HKCU:\Software\Classes\Applications\RkmGhost.exe'
Remove-IfExists $ghostRoot
Remove-IfExists $ghostApp
New-Item -Path $ghostOW -Force | Out-Null
New-ItemProperty -Path $ghostOW -Name 'a' -Value 'RkmGhost.exe' -PropertyType String -Force | Out-Null
New-ItemProperty -Path $ghostOW -Name 'MRUList' -Value 'a' -PropertyType String -Force | Out-Null
New-Item -Path "$ghostApp\shell\open\command" -Force | Out-Null
Set-ItemProperty -Path "$ghostApp\shell\open\command" -Name '(default)' `
    -Value '"C:\__rkm_missing__\RkmGhost.exe" "%1"'
$ghostFile = Join-Path $env:TEMP 'rkm-ghost.rkmowghost'
'x' | Set-Content $ghostFile

[Probe]::SendTarget($main, $ghostFile)
[void](Wait-Load 120)
[Probe]::SetText($search, 'RkmGhost')
Start-Sleep -Milliseconds 900
$grows = [Probe]::Msg($list, [Probe]::LVM_GETITEMCOUNT)
Write-Host "ghost rows: $grows"
Check ($grows -eq 1) 'a dead "open with" entry shows up as one row'

[Click]::Row($list, 40, 34)
Start-Sleep -Milliseconds 1000
$gd = ([Probe]::Text($detail) -replace "`r`n", ' | ')
Write-Host "ghost detail: $($gd.Substring(0, [Math]::Min(170, $gd.Length)))"
Check ($gd -match '应用注册项：存在' -and $gd -match '程序文件：不存在') 'the detail pane explains why the entry is dead'
Check ($gd -match '默认应用') 'the detail pane points at 默认应用 for changing the default program'
Check ($gd -match '清理打开方式') 'the detail pane says which action can remove it'
Check ([Probe]::Enabled((BtnH 15))) '清理 is enabled once the dead row is selected'

[Probe]::ClickButton($main, 1115)      # IDC_BTN_BASE + BTN_CLEAN
$cdlg = Wait-Dialog 15
$ctext = DialogText $cdlg
Write-Host "confirm dialog: $cdlg  body: $ctext"
Check ($cdlg -ne [IntPtr]::Zero) '清理 asks for confirmation before touching the registry'
Check ($ctext -match '撤销') 'the confirmation promises the change can be undone'
if ($cdlg -ne [IntPtr]::Zero) {
    [Probe]::ClickButton($cdlg, 6)                                 # IDYES
    [void](Wait-Gone $cdlg 15)
}
$rdlg = Wait-Dialog 15
$rtext = DialogText $rdlg
Write-Host "result dialog: $rdlg  body: $rtext"
Check ($rdlg -ne [IntPtr]::Zero) '清理 reports what it did'
Check ($rtext -match '移除|Removed') 'the result names the cleanup'
for ($i = 0; $i -lt 4; $i++) {
    $d = [Probe]::FindDialog($proc.Id)
    if ($d -eq [IntPtr]::Zero) { break }
    [Probe]::ClickButton($d, 1)                                    # IDOK
    Start-Sleep -Milliseconds 500
    if ([Click]::IsWindow($d)) { [Probe]::CloseWindow($d) }
    Start-Sleep -Milliseconds 500
}
Start-Sleep -Seconds 1
$gleft = [bool](Get-ItemProperty -Path $ghostOW -Name 'a' -ErrorAction SilentlyContinue)
Write-Host "after clean: history value left = $gleft, app key left = $(Test-Path $ghostApp), rows = $([Probe]::Msg($list, [Probe]::LVM_GETITEMCOUNT))"
Check (-not $gleft) 'the "open with" history value is gone from the registry'
Check (-not (Test-Path $ghostApp)) 'the dead app registration is gone from the registry'
Check ([Probe]::Msg($list, [Probe]::LVM_GETITEMCOUNT) -eq 0) 'the cleaned row leaves the list'
Check ([Probe]::Text($statuslabel) -match '已清理') 'the status bar reports the cleanup'
Check ([Probe]::Enabled((BtnH 9))) '撤销 is live after the cleanup'

[Probe]::ClickButton($main, 1109)      # IDC_BTN_BASE + BTN_UNDO
$u1 = Wait-Dialog 15
$umsg = DialogText $u1
Write-Host "undo dialog: $u1  body: $umsg"
Check ($umsg -match '已撤销清理') '撤销 reports that both halves came back'
for ($i = 0; $i -lt 4; $i++) {
    $d = [Probe]::FindDialog($proc.Id)
    if ($d -eq [IntPtr]::Zero) { break }
    [Probe]::ClickButton($d, 1)
    Start-Sleep -Milliseconds 500
    if ([Click]::IsWindow($d)) { [Probe]::CloseWindow($d) }
    Start-Sleep -Milliseconds 500
}
Start-Sleep -Seconds 1
$gback = [bool](Get-ItemProperty -Path $ghostOW -Name 'a' -ErrorAction SilentlyContinue)
Write-Host "after undo: history value back = $gback, app key back = $(Test-Path $ghostApp), rows = $([Probe]::Msg($list, [Probe]::LVM_GETITEMCOUNT))"
Check $gback 'one 撤销 puts the history value back'
Check (Test-Path $ghostApp) 'one 撤销 puts the app registration back'
Check ([Probe]::Msg($list, [Probe]::LVM_GETITEMCOUNT) -eq 1) 'the row is listed again after the undo'
Check ([Probe]::Text($statuslabel) -notmatch '^已清理') 'the cleanup message is cleared once it is undone'

[Probe]::SetText($search, '')
Remove-IfExists $ghostRoot
Remove-IfExists $ghostApp
Remove-IfExists $ghostFile
$proc.Refresh()
Check (-not $proc.HasExited) 'app survives the cleanup and its undo'

# ---- 工具 > 清理注册表残留: its own window, its own list ------------------
# The leftovers window is a separate top-level window (class RkmOrphan). It must
# open, scan on its own, list what it finds, and let the user tick rows. It is
# NOT modal: the main window stays usable while it is up.
$orphItem = 'HKCU:\Software\Classes\.rkmorphprobe'
Remove-IfExists $orphItem
New-Item -Path $orphItem -Force | Out-Null
Set-ItemProperty -Path $orphItem -Name '(default)' -Value 'Rkm.Orphan.Missing.9'

[Probe]::ClickButton($main, 2004)      # IDM_ORPHAN
# FindByClass takes the owning process id, and the window is created from a
# posted WM_COMMAND, so give it a moment to appear.
$orph = [IntPtr]::Zero
for ($i = 0; $i -lt 40 -and $orph -eq [IntPtr]::Zero; $i++) {
    Start-Sleep -Milliseconds 100
    $orph = [Probe]::FindByClass([uint32]$proc.Id, 'RkmOrphan')
}
Check ($orph -ne [IntPtr]::Zero) '工具 > 清理注册表残留 opens its window'
if ($orph -ne [IntPtr]::Zero) {
    $orphKids = [Probe]::Children($orph)
    $orphList = ($orphKids | Where-Object { $_.Cls -eq 'SysListView32' } | Select-Object -First 1).H
    $orphStatus = ($orphKids | Where-Object { $_.Id -eq 2405 } | Select-Object -First 1).H
    Check ($orphList -ne [IntPtr]::Zero) 'the leftovers window has its own list'

    # opening it scans immediately, so the dangling probe must already be listed
    Start-Sleep -Milliseconds 1200
    $orn = [Probe]::Msg($orphList, [Probe]::LVM_GETITEMCOUNT)
    Write-Host "orphan window rows = $orn"
    Check ($orn -ge 1) 'opening the window scans and lists leftovers'
    Check ([Probe]::Text($orphStatus) -match '残留|leftover') 'the status line reports the leftover count'

    # the confirm button must stay dead until something is ticked
    $orphClean = ($orphKids | Where-Object { $_.Id -eq 2413 } | Select-Object -First 1).H
    $orphHklm  = ($orphKids | Where-Object { $_.Id -eq 2406 } | Select-Object -First 1).H
    Check ($orphHklm -ne [IntPtr]::Zero) 'the leftovers window has the optional HKLM checkbox'
    Check (-not [Probe]::Enabled($orphClean)) '清理选中项 is disabled with nothing ticked'

    # Select All / Select None / click checkbox on row 0 (LVS_OWNERDATA regression guard)
    [Probe]::ClickButton($orph, 2411)   # IDC_OR_ALL
    Start-Sleep -Milliseconds 400
    Check ([Probe]::Enabled($orphClean)) '全选 enables 清理选中项'
    # 只读导出与界面的全选数量必须一致，不触发清理。
    $report = Join-Path (Split-Path $Exe -Parent) "orphan-ui-$PID.txt"
    try {
        & $Exe --orphan $report | Out-Null
        $rows = Get-Content -Encoding utf8 $report
        $total = @($rows | Where-Object { $_ -match '^\[\d+\]' }).Count
        $locked = @($rows | Where-Object { $_ -match 'detail= (【[^】]*只读[^】]*】|\[[^\]]*read-only\])' }).Count
        $counts = [regex]::Matches([Probe]::Text($orphStatus), '\d+')
        Check ($counts.Count -ge 2 -and [int]$counts[0].Value -eq $total -and [int]$counts[1].Value -eq ($total - $locked)) 'select all skips read-only associations'
    } finally { Remove-Item -LiteralPath $report -ErrorAction SilentlyContinue }

    [Probe]::ClickButton($orph, 2412)   # IDC_OR_NONE
    Start-Sleep -Milliseconds 400
    Check (-not [Probe]::Enabled($orphClean)) '全不选 disables 清理选中项 again'
    [Click]::Row($orphList, 12, 34)
    Start-Sleep -Milliseconds 400
    Check ([Probe]::Enabled($orphClean)) 'clicking row 0 checkbox toggles selection in virtual ListView'

    # non-modal: the main window must still answer
    Check ([Probe]::Responds($main, 500)) 'the leftovers window does not block the main window'

    [Probe]::CloseWindow($orph)
    Start-Sleep -Milliseconds 400
    Check (-not $proc.HasExited) 'app survives the leftovers window'
}

Remove-IfExists $orphItem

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
$proc = Start-Process -FilePath $Exe -ArgumentList '--advanced' -NoNewWindow -PassThru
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
