# ContextMenuCleaner build script
#
# Toolchain: portable w64devkit (MinGW-w64 GCC), no MSVC / no admin required.
#   https://github.com/skeeto/w64devkit/releases
# Override the location with:  $env:W64DEVKIT = "C:\path\to\w64devkit"

param(
    [switch]$Clean,
    [switch]$HistoryTest,
    [switch]$Publish,
    [switch]$Verbose,
    [string]$Toolchain = $env:W64DEVKIT
)

$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot
$out  = Join-Path $root 'build'

# Newer w64devkit (2.x) drops the bare bin\gcc.exe: the compiler is only
# bin\x86_64-w64-mingw32-gcc-<ver>.exe, with the short names behind busybox
# applets that a Windows-native shell cannot follow. Resolve the real file.
function Test-RealTool([string]$p) {
    if (-not $p -or -not (Test-Path $p)) { return $false }
    # The alias forwarders are all exactly 17040 bytes and refuse to start
    # outside w64devkit's own shell.
    return ((Get-Item $p).Length -ne 17040)
}

function Find-Gcc([string]$kit) {
    if (-not $kit) { return $null }
    $bin = Join-Path $kit 'bin'
    $plain = Join-Path $bin 'gcc.exe'
    if (Test-RealTool $plain) { return $plain }
    $v = Get-ChildItem $bin -Filter 'x86_64-w64-mingw32-gcc-*.exe' -ErrorAction SilentlyContinue |
         Where-Object { $_.Name -match 'gcc-\d' -and $_.Length -ne 17040 } |
         Sort-Object Name -Descending | Select-Object -First 1
    if ($v) { return $v.FullName }
    return $null
}

if (-not $Toolchain) {
    foreach ($c in @(
        "$env:LOCALAPPDATA\w64devkit",
        'C:\w64devkit',
        'C:\tools\w64devkit',
        "$env:USERPROFILE\App\work\tools\w64devkit"
    )) { if (Find-Gcc $c) { $Toolchain = $c; break } }
}

if (-not $Toolchain) {
    $pathGcc = Get-Command gcc -ErrorAction SilentlyContinue
    if ($pathGcc) {
        $cand = Split-Path (Split-Path $pathGcc.Source -Parent) -Parent
        if (Find-Gcc $cand) { $Toolchain = $cand }
    }
}

$gcc = Find-Gcc $Toolchain
if (-not $gcc) {
    throw "w64devkit / MinGW-w64 not found. Set `$env:W64DEVKIT to its folder (must contain bin\gcc.exe or bin\x86_64-w64-mingw32-gcc-<ver>.exe)."
}

$windres = Join-Path $Toolchain 'bin\windres.exe'
if (-not (Test-RealTool $windres)) {
    $windresCross = Join-Path $Toolchain 'bin\x86_64-w64-mingw32-windres.exe'
    if (Test-RealTool $windresCross) { $windres = $windresCross } else { $windres = $null }
}

# gcc shells out to `as` for every translation unit. A w64devkit extraction that
# kept only the small "alias" forwarders (each ~17 KB) but lost the real
# binutils has no as.exe at all, and the failure surfaces as the confusing
# "cannot execute 'as': CreateProcess: No such file or directory". Say what is
# actually wrong instead.
$asPath = Join-Path $Toolchain 'bin\as.exe'
$asCross = Join-Path $Toolchain 'bin\x86_64-w64-mingw32-as.exe'
if (-not (Test-RealTool $asPath) -and -not (Test-RealTool $asCross)) {
    throw ("The toolchain at '$Toolchain' has no working assembler (as.exe). " +
           "gcc cannot compile without it. Re-extract a complete w64devkit from " +
           "https://github.com/skeeto/w64devkit/releases - the current folder " +
           "only kept the small alias forwarders, not the real binutils.")
}

# gcc shells out to as/ld from its own bin directory, so it must be on PATH.
$env:Path = (Join-Path $Toolchain 'bin') + ';' + $env:Path

if ($Clean -and (Test-Path $out)) { Remove-Item $out -Recurse -Force }
New-Item -ItemType Directory -Force -Path $out | Out-Null

# ---- size-oriented flags -------------------------------------------------
$cflags = @(
    '-std=c11',
    '-municode',
    '-mwindows',
    '-Os',
    '-nostdlib',
    '-ffreestanding',
    '-fno-ident',
    '-fno-stack-protector',
    '-fno-asynchronous-unwind-tables',
    '-fno-unwind-tables',
    '-ffunction-sections',
    '-fdata-sections',
    '-fmerge-all-constants',
    '-fno-omit-frame-pointer',
    '-Wall',
    '-Wextra',
    '-Wno-unused-parameter',
    '-Wno-cast-function-type',
    '-DUNICODE',
    '-D_UNICODE',
    '-DWINVER=0x0A00',
    '-D_WIN32_WINNT=0x0A00'
)

$ldflags = @(
    '-Wl,--gc-sections',
    '-Wl,-e,wWinMainCRTStartup',
    '-Wl,--no-insert-timestamp',
    '-s'
)

$libs = @('-lkernel32', '-luser32', '-ladvapi32', '-lcomctl32', '-lshell32', '-lshlwapi', '-lgdi32', '-lole32', '-luuid', '-lgcc')

$sources = Get-ChildItem (Join-Path $root 'src\*.c') | ForEach-Object { $_.FullName }

$target = Join-Path $out 'ContextMenuCleaner.exe'
if ($HistoryTest) {
    $sources = @($sources | Where-Object { (Split-Path $_ -Leaf) -notin 'main.c','act.c','history.c','pair.c' })
    $sources += Join-Path $root 'tools\history-test.c'
    $target = Join-Path $out 'HistoryTest.exe'
}
$rcFile = Join-Path $root 'src\rkm.rc'
$resObj = Join-Path $out 'rkm.res.o'

Write-Host "toolchain : $Toolchain" -ForegroundColor DarkGray
Write-Host "compiling $($sources.Count) sources..." -ForegroundColor Cyan

if (!$windres -or !(Test-Path $rcFile)) { throw 'Missing windres or rkm.rc. Cannot embed app icon and manifest.' }
if (Test-Path $resObj) { Remove-Item $resObj -Force }
& $windres -I (Join-Path $root 'src') -i $rcFile -o $resObj -O coff
if ($LASTEXITCODE -ne 0) { throw "windres failed with exit code $LASTEXITCODE" }

# $args is a PowerShell automatic variable: assigning to it does not drive the
# call operator, so the build silently kept whatever argument list happened to
# be in scope and reported "built" even when gcc never compiled anything (a
# stale exe from an earlier run looked like a successful build). Use a normal
# variable, and delete the target first so a failed build cannot leave an old
# binary behind to be mistaken for a new one.
$gccArgs = @()
$gccArgs += $cflags
$gccArgs += $sources
if ($resObj) { $gccArgs += $resObj }
$gccArgs += '-o'; $gccArgs += $target
$gccArgs += $ldflags
$gccArgs += $libs

if (Test-Path $target) { Remove-Item $target -Force }

if ($Verbose) { Write-Host "$gcc $($gccArgs -join ' ')" -ForegroundColor DarkGray }

& $gcc @gccArgs
if ($LASTEXITCODE -ne 0) { throw "gcc failed with exit code $LASTEXITCODE" }
if (-not (Test-Path $target)) { throw "gcc reported success but produced no $target" }

$size = (Get-Item $target).Length
Write-Host ("built : {0}  ({1} bytes / {2:N1} KB)" -f $target, $size, ($size / 1KB)) -ForegroundColor Green

if ($Verbose) {
    Write-Host "`n--- sections ---" -ForegroundColor DarkGray
    & (Join-Path $Toolchain 'bin\objdump.exe') -h $target
    Write-Host "`n--- imports ---" -ForegroundColor DarkGray
    & (Join-Path $Toolchain 'bin\objdump.exe') -p $target | Select-String 'DLL Name'
}

# 发布到当前用户的应用目录，保留项目内的测试数据，不修改文件权限。
if ($Publish -and !$HistoryTest) {
    $dir = Join-Path $env:LOCALAPPDATA 'Programs\ContextMenuCleaner'
    New-Item -ItemType Directory -Path $dir -Force | Out-Null
    $release = Join-Path $dir 'ContextMenuCleaner.exe'
    Copy-Item -LiteralPath $target -Destination $release
    if ((Get-FileHash $target).Hash -ne (Get-FileHash $release).Hash) { throw 'Published file verification failed' }
    Write-Host "Published $release"
}
