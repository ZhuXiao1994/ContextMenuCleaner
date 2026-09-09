# tools/test.ps1 - run the whole verification suite.
#
#   1. build
#   2. headless self-test  (registry scan + every mutation + undo)
#   3. live GUI probe      (controls exist, list populates, search filters,
#                           detail pane fills, lazy extension list expands)
#
# Usage: pwsh -File tools/test.ps1

param(
    [switch]$SkipBuild,
    [string]$Toolchain = $env:W64DEVKIT
)

$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$exe = Join-Path $root 'build\RightKeyManager.exe'
$failed = 0

function Step([string]$name, [scriptblock]$body) {
    Write-Host ""
    Write-Host "=== $name ===" -ForegroundColor Cyan
    try { & $body } catch { Write-Host "  ERROR: $_" -ForegroundColor Red; $script:failed++ }
}

Step 'build' {
    if ($SkipBuild) { Write-Host "  skipped"; return }
    $a = @('-NoProfile', '-File', (Join-Path $root 'build.ps1'))
    if ($Toolchain) { $a += @('-Toolchain', $Toolchain) }
    & pwsh @a
    if ($LASTEXITCODE -ne 0) { throw "build failed" }
}

Step 'headless self-test' {
    # A process with no threads left is a kernel zombie the host still holds a
    # handle to: it has no window and no code, and Kill() on it is denied.
    Get-Process RightKeyManager -ErrorAction SilentlyContinue |
        Where-Object { $_.Threads.Count -gt 0 } |
        ForEach-Object { try { $_.Kill() } catch { } }
    Start-Sleep -Milliseconds 500
    $out = Join-Path $root 'build\selftest.txt'
    Remove-Item $out -ErrorAction SilentlyContinue
    $p = Start-Process -FilePath $exe -ArgumentList '--selftest', "`"$out`"" -PassThru -Wait
    Start-Sleep -Milliseconds 600
    $text = Get-Content $out -Encoding UTF8
    $text | Where-Object { $_ -match '^(FAIL|SKIP)' } | ForEach-Object { Write-Host "  $_" -ForegroundColor Yellow }
    $text | Where-Object { $_ -match 'passed,' } | ForEach-Object { Write-Host "  $_" }
    if ($p.ExitCode -ne 0) { throw "self-test exit code $($p.ExitCode)" }
}

Step 'live GUI probe' {
    & pwsh -NoProfile -File (Join-Path $root 'tools\verify-ui.ps1')
    if ($LASTEXITCODE -ne 0) { throw "UI probe failed" }
}

Write-Host ""
if ($failed) { Write-Host "$failed suite(s) failed" -ForegroundColor Red; exit 1 }
Write-Host "ALL SUITES PASSED" -ForegroundColor Green
