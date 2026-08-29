<#
.SYNOPSIS
  Configure and build SunsetGal on Windows.

.DESCRIPTION
  Requires MSVC + Windows SDK (DX12 / DirectWrite / XAudio2 are
  Microsoft-only APIs; MinGW / GCC cannot build this project).
  Auto-detects Visual Studio via vswhere, activates vcvars64 so
  cl.exe is on PATH, then picks the best CMake generator
  (Ninja > Visual Studio 2022 > 2019 > NMake).
  Override with -Generator if auto-detection picks wrong.

.PARAMETER Config
  CMake configuration (Debug | Release). Default: Release.

.PARAMETER Clean
  Remove the build/ directory before configuring.

.PARAMETER Generator
  Force a specific CMake generator (e.g. "Ninja", "Visual Studio 17 2022").
  When empty (default), the script auto-detects.

.EXAMPLE
  .\scripts\build.cmd
  .\scripts\build.cmd -Config Debug
  .\scripts\build.cmd -Generator Ninja
#>
[CmdletBinding()]
param(
    [ValidateSet("Debug", "Release")]
    [string]$Config = "Release",

    [switch]$Clean,

    [string]$Generator = ""
)

$ErrorActionPreference = "Stop"

# ----------------------------------------------------------------------------
# MSVC detection + vcvars activation (required: DX12 / DirectWrite / XAudio2
# are Microsoft-only APIs; MinGW / GCC cannot link them).
# ----------------------------------------------------------------------------
# Capture the user's VCPKG_ROOT BEFORE vcvars runs. VS 2022's vcvars64.bat
# sets CMAKE_TOOLCHAIN_FILE to its bundled vcpkg, which would force cmake
# into vcpkg manifest mode and fail because our vcpkg.json is opt-in and
# lacks 'builtin-baseline'. We prefer FetchContent, so we neutralize the
# vcpkg auto-injection after vcvars and only honor a VCPKG_ROOT the user
# explicitly set before invoking the build script.
$userVcpkgRoot = $env:VCPKG_ROOT

$vsInstallPath = $null
$vswhere = Join-Path $env:ProgramFiles "Microsoft Visual Studio\Installer\vswhere.exe"
if (-not (Test-Path $vswhere)) {
    $vswhere = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio\Installer\vswhere.exe"
}
if (Test-Path $vswhere) {
    $candidate = & $vswhere -latest -property installationPath 2>$null
    if ($candidate) { $vsInstallPath = $candidate.Trim() }
}

if ($vsInstallPath) {
    Write-Host "==> Found Visual Studio: $vsInstallPath" -ForegroundColor Cyan
    $vcvars = Join-Path $vsInstallPath "VC\Auxiliary\Build\vcvars64.bat"
    if (Test-Path $vcvars) {
        $setOutput = & cmd.exe /c "`"$vcvars`" >NUL && set" 2>$null
        if ($setOutput) {
            foreach ($line in $setOutput) {
                if ($line -match '^([^=]+)=(.*)$') {
                    [System.Environment]::SetEnvironmentVariable($Matches[1], $Matches[2], "Process")
                }
            }
            # Neutralize vcpkg auto-injection from vcvars / VS environment.
            # This forces cmake to use whatever CMAKE_TOOLCHAIN_FILE we
            # pass explicitly (or none, falling through to FetchContent).
            Remove-Item Env:CMAKE_TOOLCHAIN_FILE   -ErrorAction SilentlyContinue
            Remove-Item Env:VCPKG_ROOT            -ErrorAction SilentlyContinue
            Remove-Item Env:VCPKG_INSTALLED_DIR    -ErrorAction SilentlyContinue
            if ($userVcpkgRoot) {
                $env:VCPKG_ROOT = $userVcpkgRoot
            }
            Write-Host "==> Activated MSVC dev environment (vcvars64)" -ForegroundColor Cyan
        }
    } else {
        Write-Host "==> WARNING: vcvars64.bat not found; cl.exe may not be on PATH" -ForegroundColor Yellow
    }
} else {
    if (Get-Command g++ -ErrorAction SilentlyContinue) {
        Write-Host ""
        Write-Host "ERROR: This project requires MSVC + Windows SDK." -ForegroundColor Red
        Write-Host "       DX12, DirectWrite, and XAudio2 are Microsoft-only APIs" -ForegroundColor Red
        Write-Host "       and are not available with MinGW / GCC." -ForegroundColor Red
        Write-Host ""
        Write-Host "Install Visual Studio 2022 (free):" -ForegroundColor Yellow
        Write-Host "  Build Tools (CLI-only, smaller, ~3 GB):" -ForegroundColor Yellow
        Write-Host "    https://aka.ms/vs/17/release/vs_BuildTools.exe" -ForegroundColor Yellow
        Write-Host "    Select: 'Desktop development with C++' workload" -ForegroundColor Yellow
        Write-Host "  Community (full IDE):" -ForegroundColor Yellow
        Write-Host "    https://visualstudio.microsoft.com/downloads/" -ForegroundColor Yellow
        Write-Host ""
        exit 1
    }
}

$root   = Resolve-Path (Join-Path $PSScriptRoot "..")
$build  = Join-Path $root "build"
$vcpkg  = $env:VCPKG_ROOT

if ($Clean -and (Test-Path $build)) {
    Write-Host "==> Removing $build" -ForegroundColor Yellow
    Remove-Item -Recurse -Force $build
}

$toolchain = @()
if ($vcpkg) {
    $toolchain = @("-DCMAKE_TOOLCHAIN_FILE=$vcpkg/scripts/buildsystems/vcpkg.cmake")
} else {
    Write-Host "VCPKG_ROOT not set; engine/CMakeLists.txt will FetchContent fmt + spdlog on first configure." -ForegroundColor Yellow
}

if (-not (Test-Path $build)) {
    New-Item -ItemType Directory -Path $build | Out-Null
}

function Resolve-SunsetGenerator {
    param([string]$Requested)

    if ($Requested) { return $Requested }

    # 1) Ninja (fastest; uses the MSVC compiler activated above)
    if (Get-Command ninja -ErrorAction SilentlyContinue) {
        return "Ninja"
    }

    # 2) Visual Studio (via vswhere)
    $vswhere = Join-Path $env:ProgramFiles "Microsoft Visual Studio\Installer\vswhere.exe"
    if (-not (Test-Path $vswhere)) {
        $vswhere = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio\Installer\vswhere.exe"
    }
    if (Test-Path $vswhere) {
        $latest = & $vswhere -latest -property installationPath 2>$null
        if ($latest) {
            $verFile = Join-Path $latest "VC\Auxiliary\Build\Microsoft.VCToolsVersion.default.txt"
            if (Test-Path $verFile) {
                $ver = (Get-Content $verFile -Raw).Trim()
                if ($ver -match '^(\d+)\.') {
                    $major = [int]$Matches[1]
                    if ($major -ge 17) { return "Visual Studio 17 2022" }
                    if ($major -ge 16) { return "Visual Studio 16 2019" }
                }
            }
        }
    }

    # 3) NMake (always present after vcvars activation)
    if (Get-Command nmake -ErrorAction SilentlyContinue) {
        return "NMake Makefiles"
    }

    return $null
}

$gen = Resolve-SunsetGenerator -Requested $Generator
if (-not $gen) {
    Write-Host ""
    Write-Host "ERROR: No suitable CMake generator found." -ForegroundColor Red
    Write-Host "       Visual Studio was found, but neither Ninja nor NMake is available." -ForegroundColor Red
    Write-Host ""
    Write-Host "Install Ninja for the fastest builds:" -ForegroundColor Yellow
    Write-Host "  winget install Ninja-build.Ninja" -ForegroundColor Yellow
    Write-Host ""
    exit 1
}

Write-Host "==> Generator: $gen" -ForegroundColor Cyan

$isMultiConfig = $gen -like "Visual Studio*"
$cfgArgs = @("-G", $gen)
if ($isMultiConfig) { $cfgArgs += @("-A", "x64") }
$cfgArgs += @("-DCMAKE_BUILD_TYPE=$Config")
# Skip FetchContent update checks (git fetch) — deps are pinned; avoids
# the configure step hanging on network/credential prompts.
$cfgArgs += @("-DFETCHCONTENT_UPDATES_DISCONNECTED=ON")
if ($toolchain.Count -gt 0) { $cfgArgs += $toolchain }
$cfgArgs += $root

# Detect mismatch with a previously cached configure and auto-recover by
# clearing build/. Checks three things:
#   1. Generator change (e.g. VS 2022 -> Ninja)
#   2. Compiler ID change (e.g. GNU -> MSVC)
#   3. Compiler path that smells like MinGW/GCC (msys64, ucrt64, mingw)
#      when vcvars just put cl.exe on PATH. Belt + suspenders because
#      the CMAKE_CXX_COMPILER_ID line can be missing or oddly formatted
#      in a cache produced by a half-configured environment.
$cacheFile = Join-Path $build "CMakeCache.txt"
if (Test-Path $cacheFile) {
    $cacheValues = @{}
    foreach ($line in (Get-Content $cacheFile -ErrorAction SilentlyContinue)) {
        if ($line -match '^([A-Z_][A-Z0-9_]*):') {
            $parts = $line -split '=', 2
            if ($parts.Count -eq 2) { $cacheValues[$Matches[1]] = $parts[1].Trim() }
        }
    }
    $cachedGen      = $cacheValues['CMAKE_GENERATOR']
    $cachedCompId   = $cacheValues['CMAKE_CXX_COMPILER_ID']
    $cachedCompPath = $cacheValues['CMAKE_CXX_COMPILER']

    $mismatches = @()
    if ($cachedGen -and $cachedGen -ne $gen) {
        $mismatches += "generator '$cachedGen' -> '$gen'"
    }
    if ($cachedCompId -and $cachedCompId -ne 'MSVC') {
        $mismatches += "compiler-id '$cachedCompId' -> MSVC"
    }
    if ($cachedCompPath -and $cachedCompPath -match '(?i)(msys|ucrt|mingw)') {
        $mismatches += "compiler-path '$cachedCompPath' looks like MinGW/GCC"
    }

    if ($mismatches.Count -gt 0) {
        Write-Host "==> Cache mismatch ($($mismatches -join '; ')); clearing build/ for reconfigure" -ForegroundColor Yellow
        Get-ChildItem -Path $build -Force | Remove-Item -Recurse -Force
    } else {
        Write-Host "==> Cache: generator='$cachedGen' compiler-id='$cachedCompId' (no mismatch)" -ForegroundColor DarkGray
    }
}

Push-Location $build
try {
    Write-Host "==> Configuring ($Config)" -ForegroundColor Cyan
    & cmake @cfgArgs
    if ($LASTEXITCODE -ne 0) { throw "CMake configure failed" }

    Write-Host "==> Building" -ForegroundColor Cyan
    & cmake --build . --config $Config --parallel
    if ($LASTEXITCODE -ne 0) { throw "CMake build failed" }

    # ── Copy to project-level bin/ (distribution directory) ──────────────
    $binDir = if ($isMultiConfig) { Join-Path $build "bin/$Config" } else { Join-Path $build "bin" }
    $libDir = if ($isMultiConfig) { Join-Path $build "lib/$Config" } else { Join-Path $build "lib" }
    $repoBin = Join-Path $PSScriptRoot "..\bin"
    $null = New-Item -ItemType Directory -Path $repoBin -Force
    foreach ($f in @("run.exe", "sunset-gal.exe", "sg_tests.exe", "python310.dll")) {
        $src = Join-Path $binDir $f
        if (Test-Path $src) { Copy-Item $src (Join-Path $repoBin $f) -Force }
    }
    Write-Host "==> Distribution: $repoBin" -ForegroundColor Green
    Write-Host ""
    Write-Host "==> Done." -ForegroundColor Green
    Write-Host "    Executables : $binDir" -ForegroundColor Green
    Write-Host "    Libraries   : $libDir" -ForegroundColor Green
}
finally {
    Pop-Location
}
