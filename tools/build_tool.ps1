#requires -Version 5.1
<#
.SYNOPSIS
  Builds a console test tool (headless simulation, frame dumper, unit test) from
  selected .c files of a project against the same static SDL2 kit as build.ps1.

.DESCRIPTION
  Unlike build.ps1 (which compiles every *.c under <ProjDir>\src into the GUI
  application), this compiles only the files you list, as a console-subsystem exe.
  Use it for tools\*.c that stub render_game() or call app_init() in --smoke-test
  mode, e.g.:
    build-tool.ps1 -ProjDir . -Sources tools\sim.c,src\game.c,src\sfx.c
    build-tool.ps1 -ProjDir . -Sources tools\shotlevel.c,src\game.c,src\render.c,src\app.c,src\sfx.c,src\sounds.c

  Include paths added automatically: <ProjDir>\src (if it exists), <ProjDir>,
  plus any -Include dirs and the SDL2 include dir.

.PARAMETER ProjDir
  Project root. Source paths may be relative to it. Default: current directory.

.PARAMETER Sources
  One or more .c files (relative to ProjDir or absolute; wildcards allowed).

.PARAMETER OutFile
  Output .exe. Default: <ProjDir>\build\<first source base name>.exe.

.PARAMETER Include
  Extra include directories (relative to ProjDir or absolute).

.PARAMETER DebugBuild
  -O0 -g, no -s / --gc-sections (for gdb).

.PARAMETER KitDir
  Kit location. Default: $env:SDL2_KIT_DIR or %LOCALAPPDATA%\sdl2-win-kit.

.PARAMETER NoSetup
  Do not auto-run setup.ps1 when the kit is missing (fail instead).

.EXAMPLE
  powershell -NoProfile -ExecutionPolicy Bypass -File build-tool.ps1 -ProjDir . -Sources tools\sim.c,src\game.c,src\sfx.c
#>
[CmdletBinding()]
param(
    [string]$ProjDir = ".",
    [Parameter(Mandatory = $true)][string[]]$Sources,
    [string]$OutFile = "",
    [string[]]$Include = @(),
    [switch]$DebugBuild,
    [string]$KitDir = "",
    [switch]$NoSetup
)

$ErrorActionPreference = 'Stop'

if (-not $KitDir) {
    if ($env:SDL2_KIT_DIR) { $KitDir = $env:SDL2_KIT_DIR } else { $KitDir = Join-Path $env:LOCALAPPDATA 'sdl2-win-kit' }
}
$KitDir = [IO.Path]::GetFullPath($KitDir)

function Find-Sdl2Root([string]$Kit) {
    if (-not (Test-Path $Kit)) { return $null }
    $dirs = Get-ChildItem -Path $Kit -Directory -Filter 'SDL2-*' -ErrorAction SilentlyContinue | Sort-Object Name -Descending
    foreach ($d in $dirs) {
        $lib = Join-Path $d.FullName 'x86_64-w64-mingw32\lib'
        if ((Test-Path (Join-Path $lib 'libSDL2.a')) -and (Test-Path (Join-Path $lib 'libSDL2main.a'))) { return $d.FullName }
    }
    return $null
}

function Test-Kit([string]$Kit) {
    $g = Join-Path $Kit 'mingw64\bin\x86_64-w64-mingw32-gcc.exe'
    if (-not (Test-Path $g)) { return $false }
    if (-not (Find-Sdl2Root $Kit)) { return $false }
    return $true
}

function Resolve-ProjPath([string]$Proj, [string]$Path) {
    if ([IO.Path]::IsPathRooted($Path)) { return $Path }
    return (Join-Path $Proj $Path)
}

try {
    if (-not (Test-Path -LiteralPath $ProjDir)) { throw "Project directory not found: $ProjDir" }
    $ProjDir = (Resolve-Path -LiteralPath $ProjDir).Path

    if (-not (Test-Kit $KitDir)) {
        if ($NoSetup) { throw "Build kit not found in $KitDir (run ..\build.ps1 first)" }
        $rootBuild = Join-Path $PSScriptRoot '..\build.ps1'
        if (-not (Test-Path $rootBuild)) { throw "build.ps1 not found at repo root: $rootBuild" }
        Write-Host "==> Build kit not found in $KitDir - running build.ps1 -NoSmokeTest (first run downloads ~290 MB)"
        & powershell -NoProfile -ExecutionPolicy Bypass -File $rootBuild -KitDir $KitDir -NoSmokeTest
        if ($LASTEXITCODE -ne 0) { throw "build.ps1 failed with exit code $LASTEXITCODE" }
        if (-not (Test-Kit $KitDir)) { throw "Build kit is still incomplete after setup: $KitDir" }
    }

    $gccBin  = Join-Path $KitDir 'mingw64\bin'
    $gcc     = Join-Path $gccBin 'x86_64-w64-mingw32-gcc.exe'
    $sdlRoot = Find-Sdl2Root $KitDir
    $sdlInc  = Join-Path $sdlRoot 'x86_64-w64-mingw32\include'
    $sdlLib  = Join-Path $sdlRoot 'x86_64-w64-mingw32\lib'
    $sdlA     = Join-Path $sdlLib 'libSDL2.a'
    $sdlMainA = Join-Path $sdlLib 'libSDL2main.a'
    $deps = @('-ldinput8', '-ldxguid', '-ldxerr8', '-luser32', '-lgdi32', '-lwinmm', '-limm32',
              '-lole32', '-loleaut32', '-lshell32', '-lsetupapi', '-lversion', '-luuid')

    # --- Resolve source files ---
    $srcFiles = @()
    foreach ($spec in $Sources) {
        foreach ($part in @($spec -split ',')) {
            $p = $part.Trim()
            if (-not $p) { continue }
            $full = Resolve-ProjPath $ProjDir $p
            $items = @(Get-ChildItem -Path $full -File -ErrorAction SilentlyContinue)
            if ($items.Count -eq 0) { throw "Source file not found: $part" }
            foreach ($it in $items) { $srcFiles += $it.FullName }
        }
    }
    if ($srcFiles.Count -eq 0) { throw "No source files given (-Sources)" }

    # --- Resolve output ---
    if ($OutFile) {
        $exePath = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutFile)
    } else {
        $base = [IO.Path]::GetFileNameWithoutExtension($srcFiles[0])
        $exePath = Join-Path $ProjDir (Join-Path 'build' "$base.exe")
    }
    $parent = Split-Path -Parent $exePath
    if ($parent -and -not (Test-Path $parent)) { New-Item -ItemType Directory -Force -Path $parent | Out-Null }

    # --- Compile + link in one gcc call (console subsystem) ---
    $cflags = @('-std=c11', '-Wall', '-Wextra', '-pedantic', '-ffunction-sections', '-fdata-sections', "-I$sdlInc")
    $srcRoot = Join-Path $ProjDir 'src'
    if (Test-Path $srcRoot) { $cflags += "-I$srcRoot" }
    $cflags += "-I$ProjDir"
    foreach ($inc in $Include) {
        $full = Resolve-ProjPath $ProjDir $inc
        if ($full) { $cflags += "-I$full" }
    }
    if ($DebugBuild) { $cflags += @('-O0', '-g') } else { $cflags += '-O2' }

    $linkFlags = @('-static', '-static-libgcc')
    if (-not $DebugBuild) { $linkFlags += @('-Wl,--gc-sections', '-Wl,-s') }

    foreach ($f in $srcFiles) {
        $rel = $f
        if ($rel.StartsWith($ProjDir, [StringComparison]::OrdinalIgnoreCase)) { $rel = $rel.Substring($ProjDir.Length).TrimStart('\') }
        Write-Host "  CC   $rel"
    }
    $ccArgs = @($cflags) + $srcFiles + @('-o', $exePath, '-lmingw32', $sdlMainA, $sdlA) + $deps + $linkFlags
    & $gcc @ccArgs
    if ($LASTEXITCODE -ne 0) { throw "Compilation/linking failed: $exePath" }

    $sizeKb = [math]::Round((Get-Item $exePath).Length / 1KB, 0)
    Write-Host ""
    Write-Host "==> TOOL OK"
    Write-Host "  EXE    : $exePath"
    Write-Host "  Size   : $sizeKb KB"
    exit 0
} catch {
    Write-Host ""
    Write-Host "TOOL BUILD FAILED: $($_.Exception.Message)" -ForegroundColor Red
    exit 1
}


