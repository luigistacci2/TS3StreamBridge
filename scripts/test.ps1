param(
    [switch]$Live,
    [string]$ServerAddr = $env:TS3SB_LIVE_ADDR
)

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot

$goExe = (Get-Command go -ErrorAction SilentlyContinue).Source
if (-not $goExe) {
    $localGo = Join-Path $env:LOCALAPPDATA "Programs\go\bin\go.exe"
    if (Test-Path $localGo) { $goExe = $localGo }
}
if (-not $goExe) { throw "Go 1.26+ not found" }

Write-Host "=== 1. Go Unit & WebView2 Viewer E2E Tests ==="
$env:CGO_ENABLED = "0"
$viewerExe = Join-Path $root "build\viewer\ts3streambridge-viewer.exe"
if (-not (Test-Path $viewerExe)) { throw "Run scripts/build.ps1 first (missing $viewerExe)" }
$env:TS3SB_VIEWER_EXE = $viewerExe
$env:TS3SB_REQUIRE_VIEWER_TEST = "1"
Push-Location (Join-Path $root "backend")
& $goExe test -count=1 -v ./...
if ($LASTEXITCODE -ne 0) { Pop-Location; throw "Go unit/viewer tests failed" }
Pop-Location

Write-Host "=== 2. C++ Plugin ABI, Menu Icon & Named Pipe Unit Tests ==="
$pluginTest = Join-Path $root "build\plugin\ts3streambridge_plugin_test.exe"
$pluginDll = Join-Path $root "build\plugin\ts3streambridge_win64.dll"
if (-not (Test-Path $pluginTest)) { throw "Run scripts/build.ps1 first" }
& $pluginTest $pluginDll
if ($LASTEXITCODE -ne 0) { throw "C++ unit tests failed" }

Write-Host "=== 3. Capture, VP9/VP8, Hardware NVENC & Borderless Self-Test ==="
$captureExe = Join-Path $root "build\capture\ts3streambridge-capture.exe"
& $captureExe --self-test
if ($LASTEXITCODE -ne 0) { throw "Capture self-test failed" }

if ($Live) {
    if ([string]::IsNullOrWhiteSpace($ServerAddr)) {
        throw "Live tests require -ServerAddr <host:port> or the TS3SB_LIVE_ADDR environment variable."
    }
    Write-Host "=== 4. Live TeamSpeak 6 Integration Tests ($ServerAddr) ==="
    $parts = $ServerAddr.Split(":")
    $hostAddr = $parts[0]
    $port = if ($parts.Length -gt 1) { $parts[1] } else { "9987" }
    & $pluginTest $pluginDll (Join-Path $root "build\backend\ts3streambridge-backend.exe") $hostAddr $port
    if ($LASTEXITCODE -ne 0) { throw "Live IPC+TS6 integration test failed" }

    $env:TS3SB_LIVE_ADDR = $ServerAddr
    $env:TS3SB_CAPTURE_EXE = $captureExe
    Push-Location (Join-Path $root "backend")
    & $goExe test -count=1 -v -tags live -run TestLive_PublishAndReceiveNVENC ./internal/publisher
    if ($LASTEXITCODE -ne 0) { Pop-Location; throw "Live VP9 WebRTC E2E test failed" }
    Pop-Location
}

Write-Host "ALL REQUESTED TESTS PASSED."
