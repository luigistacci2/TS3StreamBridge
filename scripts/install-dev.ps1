param(
    [switch]$Uninstall,
    [switch]$PurgeConfig,
    [string]$PluginsDir = (Join-Path $env:APPDATA "TS3Client\plugins")
)

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
$ts3AppData = Split-Path -Parent $PluginsDir
$subDir = Join-Path $PluginsDir "ts3streambridge_win64"
$iconSubDir = Join-Path $PluginsDir "ts3streambridge"

# Clean up any previously displaced locked binaries from earlier dev installs.
Get-ChildItem -Path $env:TEMP -Filter "ts3streambridge_replaced_*.old" -ErrorAction SilentlyContinue | ForEach-Object {
    Remove-Item -Force -ErrorAction SilentlyContinue $_.FullName
}
Get-ChildItem -Path $env:TEMP -Filter "ts6stream_replaced_*.old" -ErrorAction SilentlyContinue | ForEach-Object {
    Remove-Item -Force -ErrorAction SilentlyContinue $_.FullName
}

function Copy-ReplaceSafe {
    param(
        [Parameter(Mandatory = $true)][string]$Source,
        [Parameter(Mandatory = $true)][string]$Destination
    )
    try {
        Copy-Item -Force $Source $Destination
        return $false
    } catch [System.IO.IOException] {
        # Loaded DLL/EXE on Windows NTFS can be moved out of the plugins folder on the same volume
        # so the new binary is immediately placed on disk for TS3 Reload/Restart.
        $baseName = [System.IO.Path]::GetFileName($Destination)
        $displaced = Join-Path $env:TEMP ("ts3streambridge_replaced_{0}_{1}.old" -f $baseName, [DateTime]::UtcNow.Ticks)
        Move-Item -Force $Destination $displaced
        Copy-Item -Force $Source $Destination
        Write-Warning "Replaced in-use file '$Destination' (old image moved to '$displaced'; reload plugins or restart TS3 to load the new build)."
        return $true
    }
}

function Remove-InUseSafe {
    param(
        [Parameter(Mandatory = $true)][string]$TargetPath
    )
    if (-not (Test-Path $TargetPath)) { return $false }
    try {
        Remove-Item -Recurse -Force $TargetPath -ErrorAction Stop
        return $false
    } catch {
        $baseName = [System.IO.Path]::GetFileName($TargetPath)
        $displaced = Join-Path $env:TEMP ("ts3streambridge_replaced_legacy_{0}_{1}.old" -f $baseName, [DateTime]::UtcNow.Ticks)
        try {
            Move-Item -Force $TargetPath $displaced -ErrorAction Stop
            Write-Warning "Displaced in-use artifact '$TargetPath' to '$displaced' (restart TS3 to unload it completely)."
            return $true
        } catch {
            # If a running helper process holds the directory open as its CWD, displace/remove individual files inside it.
            if (Test-Path $TargetPath -PathType Container) {
                Get-ChildItem -Path $TargetPath -File -Recurse -ErrorAction SilentlyContinue | ForEach-Object {
                    $item = $_
                    try {
                        Remove-Item -Force $item.FullName -ErrorAction Stop
                    } catch {
                        $fDisp = Join-Path $env:TEMP ("ts3streambridge_replaced_legacy_{0}_{1}.old" -f $item.Name, [DateTime]::UtcNow.Ticks)
                        Move-Item -Force $item.FullName $fDisp -ErrorAction SilentlyContinue
                    }
                }
                Remove-Item -Recurse -Force $TargetPath -ErrorAction SilentlyContinue
            }
            if (Test-Path $TargetPath) {
                Write-Warning "Could not remove directory '$TargetPath' while a previous backend process is still running; reload plugins or restart TS3 and re-run."
                return $true
            }
            return $true
        }
    }
}

if ($Uninstall) {
    $inUse = $false
    foreach ($p in @(
        (Join-Path $PluginsDir "ts3streambridge_win64.dll"),
        $iconSubDir,
        $subDir
    )) {
        if (Test-Path $p) {
            Write-Host "Removing TS3StreamBridge artifact: $p"
            if (Remove-InUseSafe $p) { $inUse = $true }
        }
    }
    if ($PurgeConfig) {
        $cfgDir = Join-Path $ts3AppData "ts3streambridge"
        if (Test-Path $cfgDir) {
            Write-Host "Removing TS3StreamBridge config directory: $cfgDir"
            Remove-Item -Recurse -Force $cfgDir -ErrorAction SilentlyContinue
        }
    }
    Write-Host "Uninstalled TS3StreamBridge from $PluginsDir"
    if ($inUse) {
        Write-Host "NOTE: Restart TeamSpeak 3 to finish unloading any previously active binary."
    }
    exit 0
}

New-Item -ItemType Directory -Force -Path $subDir | Out-Null
New-Item -ItemType Directory -Force -Path $iconSubDir | Out-Null

# Remove legacy TS6Stream plugin artifacts to prevent duplicate plugin loading or conflicts.
$replacedInUse = $false
foreach ($legacyPath in @(
    (Join-Path $PluginsDir "ts6stream_win64.dll"),
    (Join-Path $PluginsDir "ts6stream"),
    (Join-Path $PluginsDir "ts6stream_win64")
)) {
    if (Test-Path $legacyPath) {
        Write-Host "Removing legacy TS6Stream installation artifact: $legacyPath"
        if (Remove-InUseSafe $legacyPath) { $replacedInUse = $true }
    }
}

# Migrate legacy user config and Companion identity if present and not yet migrated.
$legacyConfigDir = Join-Path $ts3AppData "ts6stream"
$newConfigDir = Join-Path $ts3AppData "ts3streambridge"
if (Test-Path $legacyConfigDir) {
    New-Item -ItemType Directory -Force -Path $newConfigDir | Out-Null
    foreach ($cfgFile in @("config.json", "identity.key")) {
        $srcCfg = Join-Path $legacyConfigDir $cfgFile
        $dstCfg = Join-Path $newConfigDir $cfgFile
        if ((Test-Path $srcCfg) -and (-not (Test-Path $dstCfg))) {
            Copy-Item -Force $srcCfg $dstCfg
            Write-Host "Migrated legacy $cfgFile -> $dstCfg"
        }
    }
}

# Remove any stray icon copy inside ts3streambridge_win64 (TS3 3.6 strips "_win64" -> plugins\ts3streambridge\stream_live.png).
Remove-Item -Force -ErrorAction SilentlyContinue (Join-Path $subDir "stream_live.png")

$dllSrc = Join-Path $root "build\plugin\ts3streambridge_win64.dll"
$iconSrc = Join-Path $root "plugin\assets\stream_live.png"
$backendSrc = Join-Path $root "build\backend\ts3streambridge-backend.exe"
$viewerSrc = Join-Path $root "build\viewer\ts3streambridge-viewer.exe"
$captureSrc = Join-Path $root "build\capture\ts3streambridge-capture.exe"
$licenseSrc = Join-Path $root "LICENSE"
$noticesSrc = Join-Path $root "THIRD_PARTY_NOTICES.md"

foreach ($f in @($dllSrc, $iconSrc, $backendSrc, $viewerSrc)) {
    if (-not (Test-Path $f)) { throw "Missing build artifact: $f. Run scripts/build.ps1 first." }
}

if (Copy-ReplaceSafe $dllSrc (Join-Path $PluginsDir "ts3streambridge_win64.dll")) { $replacedInUse = $true }
if (Copy-ReplaceSafe $iconSrc (Join-Path $iconSubDir "stream_live.png")) { $replacedInUse = $true }
if (Copy-ReplaceSafe $backendSrc (Join-Path $subDir "ts3streambridge-backend.exe")) { $replacedInUse = $true }
if (Copy-ReplaceSafe $viewerSrc (Join-Path $subDir "ts3streambridge-viewer.exe")) { $replacedInUse = $true }
if (Test-Path $captureSrc) {
    if (Copy-ReplaceSafe $captureSrc (Join-Path $subDir "ts3streambridge-capture.exe")) { $replacedInUse = $true }
}
if (Test-Path $licenseSrc) { Copy-Item -Force $licenseSrc (Join-Path $subDir "LICENSE.txt") }
if (Test-Path $noticesSrc) { Copy-Item -Force $noticesSrc (Join-Path $subDir "THIRD_PARTY_NOTICES.txt") }

Write-Host "Installed TS3StreamBridge into $PluginsDir"
Get-ChildItem (Join-Path $PluginsDir "ts3streambridge_win64.dll"), $iconSubDir, $subDir | Format-Table FullName,Length
if ($replacedInUse) {
    Write-Host "NOTE: TS3 had a previous plugin binary loaded. Click 'Reload All' in TS3 Addons -> Plugins (or restart TS3) to activate TS3StreamBridge."
}
