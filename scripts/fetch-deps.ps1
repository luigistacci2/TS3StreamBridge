param(
    [string]$WebView2Version = "1.0.3240.44",
    [string]$Ts3SdkCommit = "4aa90a53aa150cbf81e13bc97e68c0431b26499f"
)

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot

$sdkDir = Join-Path $root "third_party\ts3client-pluginsdk"
$sdkHeader = Join-Path $sdkDir "include\ts3_functions.h"
$refsSdkHeader = Join-Path $root "refs\ts3client-pluginsdk\include\ts3_functions.h"
if (-not (Test-Path $sdkHeader) -and -not (Test-Path $refsSdkHeader)) {
    Write-Host "Fetching TeamSpeak 3 Plugin SDK (API 26 headers, commit $Ts3SdkCommit)..."
    New-Item -ItemType Directory -Force -Path $sdkDir | Out-Null
    git -C $sdkDir init -q
    git -C $sdkDir remote add origin https://github.com/teamspeak/ts3client-pluginsdk.git
    git -C $sdkDir fetch --depth 1 origin $Ts3SdkCommit
    if ($LASTEXITCODE -ne 0) { throw "Failed to fetch ts3client-pluginsdk commit $Ts3SdkCommit" }
    git -C $sdkDir checkout -q FETCH_HEAD
    if ($LASTEXITCODE -ne 0) { throw "Failed to checkout ts3client-pluginsdk commit $Ts3SdkCommit" }
}

$wv2Dir = Join-Path $root "third_party\webview2"
$wv2Header = Join-Path $wv2Dir "build\native\include\WebView2.h"
$wv2Lib = Join-Path $wv2Dir "build\native\x64\WebView2LoaderStatic.lib"

if (-not (Test-Path $wv2Header) -or -not (Test-Path $wv2Lib)) {
    Write-Host "Fetching Microsoft.Web.WebView2 $WebView2Version..."
    New-Item -ItemType Directory -Force -Path $wv2Dir | Out-Null
    $nupkg = Join-Path $env:TEMP "Microsoft.Web.WebView2.$WebView2Version.nupkg.zip"
    curl.exe -fSL "https://www.nuget.org/api/v2/package/Microsoft.Web.WebView2/$WebView2Version" -o $nupkg
    if ($LASTEXITCODE -ne 0) {
        throw "Failed to download pinned Microsoft.Web.WebView2 $WebView2Version"
    }
    tar.exe -xf $nupkg -C $wv2Dir
    Remove-Item $nupkg -Force
}

$opusDir = Join-Path $root "third_party\opus"
if (-not (Test-Path (Join-Path $opusDir "CMakeLists.txt"))) {
    Write-Host "Cloning xiph/opus v1.5.2 (BSD-3-Clause)..."
    git clone --depth 1 --branch v1.5.2 https://github.com/xiph/opus.git $opusDir
    if ($LASTEXITCODE -ne 0) { throw "Failed to clone libopus" }
}

$vpxInstallDir = Join-Path $root "third_party\vpx"
$vpxHeader = Join-Path $vpxInstallDir "x64-windows-static\include\vpx\vpx_encoder.h"
$vpxLib = Join-Path $vpxInstallDir "x64-windows-static\lib\vpx.lib"
if (-not (Test-Path $vpxHeader) -or -not (Test-Path $vpxLib)) {
    Write-Host "Building libvpx (VP8/VP9, BSD-3-Clause) x64-windows-static via Visual Studio vcpkg..."
    $vcpkgCandidates = @()
    if ($env:VCPKG_ROOT) { $vcpkgCandidates += (Join-Path $env:VCPKG_ROOT "vcpkg.exe") }
    $vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
    if (Test-Path $vswhere) {
        $vsPath = (& $vswhere -latest -products * -property installationPath 2>$null).Trim()
        if ($vsPath) { $vcpkgCandidates += (Join-Path $vsPath "VC\vcpkg\vcpkg.exe") }
    }
    $found = Get-Command vcpkg -ErrorAction SilentlyContinue
    if ($found) { $vcpkgCandidates += $found.Source }

    $vcpkgExe = $vcpkgCandidates | Where-Object { $_ -and (Test-Path $_) } | Select-Object -First 1
    if (-not $vcpkgExe) {
        throw "vcpkg.exe not found (install Visual Studio C++ vcpkg component or set VCPKG_ROOT)"
    }
    $manifestDir = Join-Path $root "third_party\vpx_manifest"
    New-Item -ItemType Directory -Force -Path $manifestDir | Out-Null
    $manifestJson = @'
{
  "name": "ts3streambridge-vpx",
  "version-string": "1.0.0",
  "builtin-baseline": "93b43bed9b476f9a4d0b49137cb3f419073f2dfe",
  "dependencies": [
    "libvpx"
  ]
}
'@
    [System.IO.File]::WriteAllText((Join-Path $manifestDir "vcpkg.json"), $manifestJson, [System.Text.UTF8Encoding]::new($false))

    & $vcpkgExe install `
        --triplet=x64-windows-static `
        --x-manifest-root="$manifestDir" `
        --x-install-root="$vpxInstallDir"
    if ($LASTEXITCODE -ne 0) { throw "Failed to build libvpx via vcpkg" }
}

Write-Host "Dependencies ready: TS3 Plugin SDK, WebView2 SDK, libopus v1.5.2, and libvpx (VP8/VP9 static) verified."
