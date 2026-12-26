param(
    [ValidateSet("Release", "Debug")]
    [string]$Config = "Release"
)

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot

& (Join-Path $PSScriptRoot "fetch-deps.ps1")

# Locate Visual Studio (vcvars64, cmake, ninja)
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
if (-not (Test-Path $vswhere)) { throw "vswhere.exe not found; install Visual Studio with the Desktop development with C++ workload" }
$vsPath = (& $vswhere -latest -products * -property installationPath).Trim()
$vcvars = Join-Path $vsPath "VC\Auxiliary\Build\vcvars64.bat"
$cmake = Join-Path $vsPath "Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"
$ninja = Join-Path $vsPath "Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja\ninja.exe"

# Locate Go 1.26+
$goExe = (Get-Command go -ErrorAction SilentlyContinue).Source
if (-not $goExe) {
    $localGo = Join-Path $env:LOCALAPPDATA "Programs\go\bin\go.exe"
    if (Test-Path $localGo) { $goExe = $localGo }
}
if (-not $goExe) { throw "Go 1.26+ not found on PATH or under $env:LOCALAPPDATA\Programs\go\bin" }

Write-Host "=== Building TS3StreamBridge C++ targets ($Config, x64 /MT) ==="
Push-Location $root
cmd.exe /c "call `"$vcvars`" && `"$cmake`" -S plugin -B build/plugin -G Ninja -DCMAKE_MAKE_PROGRAM=`"$ninja`" -DCMAKE_BUILD_TYPE=$Config && `"$cmake`" --build build/plugin && `"$cmake`" -S viewer -B build/viewer -G Ninja -DCMAKE_MAKE_PROGRAM=`"$ninja`" -DCMAKE_BUILD_TYPE=$Config && `"$cmake`" --build build/viewer && `"$cmake`" -S capture -B build/capture -G Ninja -DCMAKE_MAKE_PROGRAM=`"$ninja`" -DCMAKE_BUILD_TYPE=$Config && `"$cmake`" --build build/capture"
if ($LASTEXITCODE -ne 0) { Pop-Location; throw "C++ build failed" }

Write-Host "=== Building TS3StreamBridge Go backend (CGO_ENABLED=0, -trimpath, windows/amd64) ==="
$env:CGO_ENABLED = "0"
Push-Location (Join-Path $root "backend")
New-Item -ItemType Directory -Force -Path (Join-Path $root "build\backend") | Out-Null
& $goExe build -trimpath -buildvcs=false -ldflags="-s -w" -o (Join-Path $root "build\backend\ts3streambridge-backend.exe") ./cmd/ts3streambridge-backend
if ($LASTEXITCODE -ne 0) { Pop-Location; Pop-Location; throw "Go build failed" }
Pop-Location
Pop-Location

Write-Host "=== Build Complete ==="
Get-ChildItem `
    (Join-Path $root "build\plugin\ts3streambridge_win64.dll"), `
    (Join-Path $root "build\backend\ts3streambridge-backend.exe"), `
    (Join-Path $root "build\viewer\ts3streambridge-viewer.exe"), `
    (Join-Path $root "build\capture\ts3streambridge-capture.exe") | Format-Table FullName,Length
