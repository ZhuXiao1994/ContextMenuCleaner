# RightKeyManager build script
#
# Toolchain: portable w64devkit (MinGW-w64 GCC), no MSVC / no admin required.
#   https://github.com/skeeto/w64devkit/releases
# Override the location with:  $env:W64DEVKIT = "C:\path\to\w64devkit"

param(
    [switch]$Clean,
    [switch]$Verbose,
    [string]$Toolchain = $env:W64DEVKIT
)

$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot
$out  = Join-Path $root 'build'

if (-not $Toolchain) {
    foreach ($c in @(
        'C:\Users\94438\App\work\tools\w64devkit',
        "$env:LOCALAPPDATA\w64devkit",
        'C:\w64devkit',
        'C:\tools\w64devkit'
    )) { if (Test-Path (Join-Path $c 'bin\gcc.exe')) { $Toolchain = $c; break } }
}
if (-not $Toolchain -or -not (Test-Path (Join-Path $Toolchain 'bin\gcc.exe'))) {
    throw "w64devkit not found. Set `$env:W64DEVKIT to its folder (must contain bin\gcc.exe)."
}

$gcc = Join-Path $Toolchain 'bin\gcc.exe'
$windres = Join-Path $Toolchain 'bin\windres.exe'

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

$target = Join-Path $out 'RightKeyManager.exe'

Write-Host "toolchain : $Toolchain" -ForegroundColor DarkGray
Write-Host "compiling $($sources.Count) sources..." -ForegroundColor Cyan

$args = @()
$args += $cflags
$args += $sources
$args += '-o'; $args += $target
$args += $ldflags
$args += $libs

if ($Verbose) { Write-Host "$gcc $($args -join ' ')" -ForegroundColor DarkGray }

& $gcc @args
if ($LASTEXITCODE -ne 0) { throw "gcc failed with exit code $LASTEXITCODE" }

$size = (Get-Item $target).Length
Write-Host ("built : {0}  ({1} bytes / {2:N1} KB)" -f $target, $size, ($size / 1KB)) -ForegroundColor Green

if ($Verbose) {
    Write-Host "`n--- sections ---" -ForegroundColor DarkGray
    & (Join-Path $Toolchain 'bin\objdump.exe') -h $target
    Write-Host "`n--- imports ---" -ForegroundColor DarkGray
    & (Join-Path $Toolchain 'bin\objdump.exe') -p $target | Select-String 'DLL Name'
}
