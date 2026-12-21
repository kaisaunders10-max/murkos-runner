#Requires -Version 5.1
<#
    build_project.ps1 - configure + build the mk_server DLL via vcpkg + CMake.

    Place next to mk_server.h / mk_server.cpp / CMakeLists.txt and run:
        powershell -ExecutionPolicy Bypass -File .\build_project.ps1

    Switched to the x64-windows-static triplet, so libsodium + minhook are
    baked into mk_server.dll (no loose runtime DLLs). The triplet changed, so
    run once with -Clean to wipe the old dynamic build cache:
        powershell -ExecutionPolicy Bypass -File .\build_project.ps1 -Clean

    Open "Developer Command Prompt / PowerShell for VS" before running so
    cmake + the compiler are on PATH. By default CMake auto-selects the newest
    installed Visual Studio; force one with -Generator "Visual Studio 18 2026".
#>

[CmdletBinding()]
param(
    [string]$Triplet   = 'x64-windows-static',
    [string]$Config    = 'Release',
    [string]$Generator = '',        # empty = let CMake pick the newest installed VS
    [switch]$Clean                  # wipe build\ before configuring
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

# --- absolute paths ---------------------------------------------------------
$Root = if ($PSScriptRoot) { $PSScriptRoot } else { (Get-Location).Path }
$VcpkgDir  = Join-Path $Root 'vcpkg'
$BuildDir  = Join-Path $Root 'build'
$VcpkgExe  = Join-Path $VcpkgDir 'vcpkg.exe'
$Toolchain = Join-Path $VcpkgDir 'scripts\buildsystems\vcpkg.cmake'

function Invoke-Step {
    param([Parameter(Mandatory)][string]$What,
          [Parameter(Mandatory)][scriptblock]$Do)
    Write-Host "==> $What" -ForegroundColor Cyan
    & $Do
    if ($LASTEXITCODE -ne 0) { throw "$What failed (exit code $LASTEXITCODE)." }
}

try {
    # 0. prerequisites
    foreach ($tool in 'git', 'cmake') {
        if (-not (Get-Command $tool -ErrorAction SilentlyContinue)) {
            throw "'$tool' is not on PATH. Open 'Developer PowerShell for VS' (2022 or 2026), then retry."
        }
    }
    if (-not (Test-Path (Join-Path $Root 'CMakeLists.txt'))) {
        throw "CMakeLists.txt not found in $Root. Run this script from the project folder."
    }

    # 0b. optional clean (needed when switching triplet / runtime)
    if ($Clean -and (Test-Path $BuildDir)) {
        Write-Host "==> Cleaning previous build dir" -ForegroundColor DarkGray
        Remove-Item -Recurse -Force $BuildDir
    }

    # 1. vcpkg: clone if absent
    if (-not (Test-Path $VcpkgDir)) {
        Invoke-Step 'Cloning vcpkg' { git clone https://github.com/microsoft/vcpkg.git "$VcpkgDir" }
    } else {
        Write-Host "==> vcpkg already present at $VcpkgDir" -ForegroundColor DarkGray
    }

    # 1b. bootstrap if vcpkg.exe is missing
    if (-not (Test-Path $VcpkgExe)) {
        Invoke-Step 'Bootstrapping vcpkg' { & (Join-Path $VcpkgDir 'bootstrap-vcpkg.bat') -disableMetrics }
    }

    # 2. dependencies (static triplet -> baked into the DLL)
    Invoke-Step "Installing dependencies ($Triplet)" {
        & $VcpkgExe install libsodium minhook nlohmann-json --triplet $Triplet
    }

    # 3. configure
    if (-not (Test-Path $BuildDir)) { New-Item -ItemType Directory -Path $BuildDir | Out-Null }
    $cmakeArgs = @(
        '-S', $Root, '-B', $BuildDir, '-A', 'x64',
        "-DCMAKE_TOOLCHAIN_FILE=$Toolchain",
        "-DVCPKG_TARGET_TRIPLET=$Triplet"
    )
    if ($Generator) { $cmakeArgs = @('-G', $Generator) + $cmakeArgs }
    Invoke-Step 'Configuring (CMake)' { cmake @cmakeArgs }

    # 4. build
    Invoke-Step "Building ($Config)" {
        cmake --build "$BuildDir" --config $Config --parallel
    }

    # 5. report
    $dll = Get-ChildItem -Path $BuildDir -Recurse -Filter 'mk_server.dll' -ErrorAction SilentlyContinue |
           Select-Object -First 1
    Write-Host ''
    Write-Host 'Build Complete' -ForegroundColor Green
    if ($dll) {
        Write-Host ("Output DLL: {0}" -f $dll.FullName) -ForegroundColor Green
    } else {
        Write-Warning "Build succeeded but mk_server.dll was not located under $BuildDir. Check the build log above."
    }
}
catch {
    Write-Host ''
    Write-Host ("Build FAILED: {0}" -f $_.Exception.Message) -ForegroundColor Red
    exit 1
}
