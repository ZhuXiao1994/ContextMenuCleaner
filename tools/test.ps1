# tools/test.ps1 - run the whole verification suite.
#
#   1. build
#   2. isolated registry and batch tests
#   3. workspace preview (read only)
#   4. headless self-test (temporary HKCU registrations)
#   5. advanced GUI probe
#
# Usage: pwsh -File tools/test.ps1

param(
    [switch]$SkipBuild,
    [string]$Toolchain = $env:W64DEVKIT
)

$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$exe = Join-Path $root 'build\ContextMenuCleaner.exe'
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

Step 'isolated history batch' {
    $testExe = Join-Path $root 'build\HistoryTest.exe'
    if (!$SkipBuild -or !(Test-Path $testExe)) {
        & pwsh -NoProfile -File (Join-Path $root 'build.ps1') -HistoryTest -Toolchain "$Toolchain"
        if ($LASTEXITCODE -ne 0) { throw "history build failed" }
    }
    Push-Location $root
    try {
        & $testExe | Out-Null
        if ($LASTEXITCODE -ne 0) { throw "history fixture failed at line $LASTEXITCODE" }
        Write-Host '  PASS  app catalog, menu switches, batch, conflict, rollback and undo'
    } finally { Pop-Location }
}

Step 'cleanup workspace' {
    & pwsh -NoProfile -File (Join-Path $root 'tools\verify-workspace.ps1')
    if ($LASTEXITCODE -ne 0) { throw "workspace probe failed" }
}

Step 'headless self-test' {
    # A process with no threads left is a kernel zombie the host still holds a
    # handle to: it has no window and no code, and Kill() on it is denied.
    Get-Process ContextMenuCleaner -ErrorAction SilentlyContinue |
        Where-Object { $_.Threads.Count -gt 0 } |
        ForEach-Object { try { $_.Kill() } catch { } }
    Start-Sleep -Milliseconds 500
    $out = Join-Path $root 'build\selftest.txt'
    if (Test-Path $out) { Remove-Item $out -Force -ErrorAction SilentlyContinue }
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
