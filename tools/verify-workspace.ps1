# 只读 UI 探测。只打开预览并取消，禁止提交或撤销真实数据。
param([string]$Exe="$PSScriptRoot\..\build\ContextMenuCleaner.exe")
$ErrorActionPreference='Stop'
$source=Get-Content "$PSScriptRoot\verify-ui.ps1" -Raw
$helper=[regex]::Match($source,"(?s)Add-Type @'\r?\n(.*?)\r?\n'@")
Add-Type $helper.Groups[1].Value
function Check($ok,$name) { if(!$ok){throw $name};Write-Host "PASS $name" }
function ControlOf($id) { ($kids | Where-Object Id -eq $id).H }
function ClickControl($id) {
    [Probe]::ClickButton($main,$id)
    if($id -ge 1200 -and $id -le 1205){
        $expected=[Probe]::Text((ControlOf $id))
        for($i=0;$i -lt 100;$i++){
            Start-Sleep -Milliseconds 50
            if([Probe]::Text((ControlOf 1315)) -eq $expected){break}
        }
        if($i -eq 100){throw "Page switch timed out: $id"}
    }
    Start-Sleep -Milliseconds 250
}
function WaitScan {
    for($i=0;$i -lt 900;$i++){
        if($proc.HasExited){throw "Exited during scan: $($proc.ExitCode)"}
        if([Probe]::Enabled((ControlOf 1200)) -and [Probe]::Enabled((ControlOf 1302)) -and [Probe]::Responds($main,1000)){break}
        Start-Sleep -Milliseconds 100
    }
    Check ($i -lt 900) 'scan completed'
}
$proc=Start-Process -FilePath $Exe -NoNewWindow -PassThru
try {
    for($i=0;$i -lt 100;$i++){
        Start-Sleep -Milliseconds 100
        $proc.Refresh()
        $main=$proc.MainWindowHandle
        if($main -ne [IntPtr]::Zero) {
            $kids=[Probe]::Children($main)
            if((ControlOf 1205) -and (ControlOf 1300)){break}
        }
    }
    Check ($main -ne [IntPtr]::Zero -and $null -ne (ControlOf 1205)) 'workspace ready'
    Check ([Probe]::Msg($main,0x7f) -ne 0) 'main window small icon'
    foreach($id in 1200..1205){Check ([Probe]::Visible((ControlOf $id))) "navigation $id"}
    $query=ControlOf 1300
    [Probe]::SetText($query,'Notepad--')
    ClickControl 1302
    Check ([Probe]::Responds($main,1000)) 'background scan'
    WaitScan
    Check ([Probe]::Text((ControlOf 1309)) -match 'Notepad--.exe') 'name without suffix'
    Write-Host ([Probe]::Text((ControlOf 1309)))
    if([Probe]::Visible((ControlOf 1318))){
        $before=[Probe]::Text((ControlOf 1318))
        Write-Host $before
        Check ([Probe]::Visible((ControlOf 1319))) 'default app settings entry'
        ClickControl 1318
        Check ([Probe]::Text((ControlOf 1318)) -ne $before) 'expand old references'
        $open=[Probe]::Text((ControlOf 1318))
        ClickControl 1205
        ClickControl 1200
        Check ([Probe]::Enabled((ControlOf 1302)) -and [Probe]::Text((ControlOf 1318)) -eq $open) 'expanded references survive navigation'
        ClickControl 1318
        Check ([Probe]::Text((ControlOf 1318)) -eq $before) 'collapse old references'
    }
    if([Probe]::Visible((ControlOf 1306))){
        ClickControl 1306
        ClickControl 1307
        ClickControl 1305
        Check ([Probe]::Responds($main,1000)) 'modern and classic filters'
    }
    ClickControl 1317
    if([Probe]::Enabled((ControlOf 1311))){
        $count=[Probe]::Text((ControlOf 1310))
        if([Probe]::Visible((ControlOf 1306))){
            ClickControl 1306
            Check ([Probe]::Enabled((ControlOf 1311))) 'selection preserved outside filter'
            ClickControl 1305
            Check ([Probe]::Text((ControlOf 1310)) -eq $count) 'selection count after filters'
        }
        ClickControl 1311
        $dlg=[Probe]::FindDialog($proc.Id)
        $text=([Probe]::Children($dlg) | Where-Object Id -eq 313).H
        Check ($text -and [Probe]::Text($text).Length -gt 0) 'preview populated'
        if([Probe]::Text($text) -match 'OpenWithProgids\\sql_auto_file'){
            Check ([Probe]::Text($text) -match '仅移除失效候选|Remove only the broken candidate') 'SQL candidate only'
        }
        $confirm=([Probe]::Children($dlg) | Where-Object Id -eq 1).H
        $readonlyMode=$count -match '低完整性|Low integrity'
        Check ($confirm -and ([Probe]::Enabled($confirm) -ne $readonlyMode)) "apply permission matches preview-only=$readonlyMode"
        [Probe]::ClickButton($dlg,2)
        Start-Sleep -Milliseconds 250
        Check ([Probe]::Enabled($main)) 'cancel preview'
        Check ([Probe]::Text((ControlOf 1310)) -eq $count) 'selection preserved after cancel'
    }
    ClickControl 1201
    [Probe]::SetText($query,'.jsonl')
    ClickControl 1302
    WaitScan
    Check ([Probe]::Text((ControlOf 1309)) -match '\.jsonl') 'extension scan'
    ClickControl 1317
    $fileCount=[Probe]::Text((ControlOf 1310))
    $fileRows=[Probe]::Msg((ControlOf 1308),0x1004)
    # 多行编辑框的 WM_SETTEXT 不触发 EN_CHANGE，用按键模拟用户追加输入。
    [void][Probe]::MsgLP($query,0xB1,[IntPtr]6,[IntPtr]6)
    [void][Probe]::MsgLP($query,0x102,[IntPtr]120,[IntPtr]1)
    Check (-not [Probe]::Enabled((ControlOf 1311))) 'changed input prevents stale apply'
    ClickControl 1200
    ClickControl 1201
    Check ([Probe]::Text($query) -eq '.jsonlx' -and [Probe]::Text((ControlOf 1309)) -match '\.jsonl') 'draft does not replace previous search'
    [Probe]::SetText($query,'.jsonl')
    ClickControl 1205
    ClickControl 1201
    Check ([Probe]::Enabled((ControlOf 1302)) -and [Probe]::Text((ControlOf 1310)) -eq $fileCount -and [Probe]::Msg((ControlOf 1308),0x1004) -eq $fileRows) 'cached file rows and checked items'
    ClickControl 1202
    [Probe]::SetText($query,$PSScriptRoot)
    ClickControl 1302
    WaitScan
    Check ([Probe]::Msg((ControlOf 1303),0xf0)) 'folder itself'
    $folderSummary=[Probe]::Text((ControlOf 1309))
    ClickControl 1304
    Check ([Probe]::Enabled((ControlOf 1302)) -and [Probe]::Msg((ControlOf 1308),0x1004) -eq 0) 'folder scope waits for explicit search'
    ClickControl 1302
    WaitScan
    ClickControl 1303
    Check ([Probe]::Enabled((ControlOf 1302)) -and [Probe]::Text((ControlOf 1309)) -eq $folderSummary) 'folder result restored'
    ClickControl 1304
    Check ([Probe]::Msg((ControlOf 1304),0xf0)) 'background'
    ClickControl 1203
    WaitScan
    $list=ControlOf 1308
    [void][Probe]::MsgLP($list,0x1014,[IntPtr]0,[IntPtr]180)
    $top=[Probe]::Msg($list,0x1027)
    ClickControl 1204
    WaitScan
    Write-Host ([Probe]::Text((ControlOf 1315))) ([Probe]::Text((ControlOf 1309)))
    Check ([Probe]::Visible((ControlOf 1316))) 'backup folder'
    ClickControl 1205
    $style=ControlOf 1314
    $caption=[Probe]::Text($style)
    Check ([Probe]::Visible($style) -and $caption -match '经典菜单|Win11|Classic|classic|无法切换|Unavailable') 'menu style replaces advanced tools'
    if([Probe]::Enabled($style)){
        ClickControl 1314
        $dlg=[Probe]::FindDialog($proc.Id)
        Check ($dlg -ne [IntPtr]::Zero) 'style confirmation'
        [Probe]::ClickButton($dlg,2)
        Start-Sleep -Milliseconds 250
        Check ([Probe]::Enabled($main) -and [Probe]::Text($style) -eq $caption) 'cancel keeps menu style'
    }
    ClickControl 1204
    Check ([Probe]::Visible((ControlOf 1302)) -and [Probe]::Enabled((ControlOf 1302))) 'backup manual refresh available'
    ClickControl 1203
    Check ([Probe]::Enabled((ControlOf 1302))) 'broken results survive navigation'
    Check ([Probe]::Msg($list,0x1027) -eq $top) "restored scroll index $top"
} finally {
    if($main -ne [IntPtr]::Zero){[Probe]::CloseWindow($main)}
    if(!$proc.WaitForExit(4000)){$proc.Kill()}
}
