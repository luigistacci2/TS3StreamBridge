param(
    [string]$Version = "0.2.0-alpha.1"
)

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
$distDir = Join-Path $root "dist"
$stageDir = Join-Path $distDir "stage_ts3plugin"
$pluginOutDir = Join-Path $stageDir "plugins"
$subDir = Join-Path $pluginOutDir "ts3streambridge_win64"
$iconSubDir = Join-Path $pluginOutDir "ts3streambridge"

if (Test-Path $stageDir) { Remove-Item -Recurse -Force $stageDir }
New-Item -ItemType Directory -Force -Path $subDir | Out-Null
New-Item -ItemType Directory -Force -Path $iconSubDir | Out-Null

$artifacts = @(
    @{ src = "build\plugin\ts3streambridge_win64.dll"; dst = (Join-Path $pluginOutDir "ts3streambridge_win64.dll") },
    @{ src = "plugin\assets\stream_live.png"; dst = (Join-Path $iconSubDir "stream_live.png") },
    @{ src = "build\backend\ts3streambridge-backend.exe"; dst = (Join-Path $subDir "ts3streambridge-backend.exe") },
    @{ src = "build\viewer\ts3streambridge-viewer.exe"; dst = (Join-Path $subDir "ts3streambridge-viewer.exe") },
    @{ src = "build\capture\ts3streambridge-capture.exe"; dst = (Join-Path $subDir "ts3streambridge-capture.exe") },
    @{ src = "LICENSE"; dst = (Join-Path $subDir "LICENSE.txt") },
    @{ src = "THIRD_PARTY_NOTICES.md"; dst = (Join-Path $subDir "THIRD_PARTY_NOTICES.txt") }
)

foreach ($a in $artifacts) {
    $fullSrc = Join-Path $root $a.src
    if (-not (Test-Path $fullSrc)) { throw "Missing artifact $fullSrc. Run scripts/build.ps1 first." }
    Copy-Item -Force $fullSrc $a.dst
}

$packageIni = @"
Name = TS3StreamBridge
Type = Plugin
Author = TS3StreamBridge Contributors
Version = $Version
Api = 26
Platforms = win64
Description = Bringing native TeamSpeak 6 screen sharing and streaming (STREAM_P2P / WebRTC) to TeamSpeak 3.\nSupports bidirectional TS3 <-> TS6 streaming, VP9/VP8 video, Opus audio, Windows Graphics Capture, system/app audio sharing, and on-demand zero-slot standby.
"@

$packageIni = $packageIni -replace "`r`n", "`n"
[System.IO.File]::WriteAllText((Join-Path $stageDir "package.ini"), $packageIni, [System.Text.UTF8Encoding]::new($false))

$outFile = Join-Path $distDir "ts3streambridge-$Version-win64.ts3_plugin"
$tmpZip = Join-Path $distDir "ts3streambridge-$Version-win64.zip"
if (Test-Path $outFile) { Remove-Item -Force $outFile }
if (Test-Path $tmpZip) { Remove-Item -Force $tmpZip }

# Build a genuine compressed ZIP archive (PK\x03\x04) with forward-slash entries (RFC/APPNOTE compliant for TS3 package_inst.exe)
Add-Type -AssemblyName System.IO.Compression
Add-Type -AssemblyName System.IO.Compression.FileSystem
$zip = [System.IO.Compression.ZipFile]::Open($tmpZip, [System.IO.Compression.ZipArchiveMode]::Create)
try {
    Get-ChildItem -Path $stageDir -Recurse -File | ForEach-Object {
        $rel = $_.FullName.Substring($stageDir.Length + 1).Replace('\', '/')
        [System.IO.Compression.ZipFileExtensions]::CreateEntryFromFile($zip, $_.FullName, $rel, [System.IO.Compression.CompressionLevel]::Optimal) | Out-Null
    }
} finally {
    $zip.Dispose()
}
Move-Item -Force $tmpZip $outFile

Remove-Item -Recurse -Force $stageDir

$magic = ([System.IO.File]::ReadAllBytes($outFile)[0..3] | ForEach-Object { $_.ToString('X2') }) -join ' '
if ($magic -ne "50 4B 03 04") { throw "Invalid ZIP magic bytes: $magic" }

$hash = (Get-FileHash -Path $outFile -Algorithm SHA256).Hash.ToLowerInvariant()
$fileName = [System.IO.Path]::GetFileName($outFile)
$sumsFile = Join-Path $distDir "SHA256SUMS.txt"
[System.IO.File]::WriteAllText($sumsFile, "$hash  $fileName`n", [System.Text.UTF8Encoding]::new($false))

Write-Host "Packaged: $outFile (ZIP magic: $magic)"
Write-Host "Size: $((Get-Item $outFile).Length) bytes"
Write-Host "SHA256: $hash"
Write-Host "Checksums written: $sumsFile"
