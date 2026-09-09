# tools/verify-ui.ps1 - functional check of the live GUI without a human looking
# at it. Launches the app, inspects the real window/controls, drives the search
# box, and asserts the list reacts.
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
    [DllImport("user32.dll", EntryPoint="GetDlgCtrlID")] static extern int GetId(IntPtr h);

    public const int WM_GETTEXT = 0x000D;
    public const int WM_SETTEXT = 0x000C;
    public const int LVM_GETITEMCOUNT = 0x1004;
    public const int TVM_GETCOUNT = 0x1105;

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
    public static void SetText(IntPtr h, string s) { SendMessageStr(h, WM_SETTEXT, IntPtr.Zero, s); }
    // GetWindowText cannot read a control owned by another process; WM_GETTEXT is marshalled.
    public static string Text(IntPtr h) {
        var sb = new StringBuilder(4096);
        SendMessageBuf(h, WM_GETTEXT, (IntPtr)4096, sb);
        return sb.ToString();
    }
}
'@

$fail = 0
function Check([bool]$cond, [string]$label) {
    if ($cond) { Write-Host "  PASS  $label" -ForegroundColor Green }
    else       { Write-Host "  FAIL  $label" -ForegroundColor Red; $script:fail++ }
}

Get-Process RightKeyManager -ErrorAction SilentlyContinue | ForEach-Object { $_.Kill() }
Start-Sleep -Milliseconds 500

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
Check (($kids | Where-Object { $_.Cls -eq 'Button' }).Count -eq 8) '8 action buttons exist'
Check ($classes -contains 'Static')        'status/static labels exist'

$tree = ($kids | Where-Object { $_.Cls -eq 'SysTreeView32' } | Select-Object -First 1).H
$list = ($kids | Where-Object { $_.Cls -eq 'SysListView32' } | Select-Object -First 1).H
$edits = $kids | Where-Object { $_.Cls -eq 'Edit' }
$search = ($edits | Where-Object { $_.Id -eq 1004 } | Select-Object -First 1).H
$detail = ($edits | Where-Object { $_.Id -eq 1003 } | Select-Object -First 1).H

$treeCount = [Probe]::Msg($tree, [Probe]::TVM_GETCOUNT)
$listCount = [Probe]::Msg($list, [Probe]::LVM_GETITEMCOUNT)
Write-Host "tree items: $treeCount   list rows: $listCount"
Check ($treeCount -ge 11) 'scope tree populated'
Check ($listCount -gt 0)  'list populated for the default scope'

# button labels
$btns = $kids | Where-Object { $_.Cls -eq 'Button' } | Sort-Object Id
$labels = ($btns | ForEach-Object { $_.Text }) -join ','
Write-Host "buttons: $labels"
Check ($labels -match '刷新') 'refresh button labelled'
Check ($labels -match '禁用' -and $labels -match '启用') 'disable/enable buttons labelled'
Check ($labels -match '经典菜单') 'win11 classic-menu button present'

# drive the search box and confirm the virtual list reacts
[Probe]::SetText($search, 'zzz-no-such-entry-zzz')
Start-Sleep -Milliseconds 800
$filtered = [Probe]::Msg($list, [Probe]::LVM_GETITEMCOUNT)
Write-Host "rows after nonsense filter: $filtered"
Check ($filtered -eq 0) 'search filter narrows the list to zero'

[Probe]::SetText($search, '')
Start-Sleep -Milliseconds 800
$restored = [Probe]::Msg($list, [Probe]::LVM_GETITEMCOUNT)
Write-Host "rows after clearing filter: $restored"
Check ($restored -eq $listCount) 'clearing the filter restores all rows'

# The detail pane fills in on selection. LVM_* messages that carry pointers are
# NOT marshalled across processes, and a blocking SendMessage(WM_LBUTTONDOWN)
# deadlocks because the ListView enters a modal drag loop - so PostMessage it.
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
[Click]::Row($list, 40, 34)
Start-Sleep -Milliseconds 900
Check ([Click]::IsWindow($list)) 'app survived the click (no crash)'
$dtxt = ([Probe]::Text($detail) -replace "`r`n", ' | ')
Write-Host "detail pane: $($dtxt.Substring(0, [Math]::Min(200, $dtxt.Length)))"
Check ($dtxt -match '路径:') 'detail pane shows the registry path on selection'

# lazy loading: expanding the "文件类型" node must enumerate extensions on demand.
# TVM_GETNEXTITEM passes an opaque item handle back to the same window, so it is
# safe across processes; TVGN_ROOT=0, TVGN_NEXT=1, TVM_EXPAND=0x1102, TVE_EXPAND=2.
$item = [Probe]::MsgLP($tree, 0x110A, [IntPtr]0, [IntPtr]0)
$roots = @()
while ($item -ne [IntPtr]::Zero -and $roots.Count -lt 20) {
    $roots += $item
    $item = [Probe]::MsgLP($tree, 0x110A, [IntPtr]1, $item)   # wParam=flag, lParam=item
}
Write-Host "root scope nodes: $($roots.Count)"
$before = [Probe]::Msg($tree, [Probe]::TVM_GETCOUNT)
if ($roots.Count -ge 10) {
    [void][Probe]::MsgLP($tree, 0x1102, [IntPtr]2, $roots[9])   # expand 文件类型
    Start-Sleep -Milliseconds 2500
}
$after = [Probe]::Msg($tree, [Probe]::TVM_GETCOUNT)
Write-Host "tree items before/after expanding 文件类型: $before -> $after"
Check ($after -gt $before + 5) 'lazy extension list loads on expand'

$proc.Kill()
Write-Host ""
if ($fail) { Write-Host "$fail check(s) failed" -ForegroundColor Red; exit 1 }
Write-Host "all UI checks passed" -ForegroundColor Green
