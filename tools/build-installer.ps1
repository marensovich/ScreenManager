<#
.SYNOPSIS
Builds dist\ScreenManager-<version>-setup.exe with Inno Setup 6.

.DESCRIPTION
Expects the PC and Android builds (tools\build-pc.ps1, tools\build-android.ps1) and the signed driver package
(tools\build-driver.ps1). Copies adb from Android Platform Tools into installer\adb, then runs iscc.

.PARAMETER PlatformTools
Folder with adb.exe, AdbWinApi.dll, AdbWinUsbApi.dll. Default: $env:ANDROID_HOME\platform-tools, else the SDK
from android\local.properties.
#>
param([string]$PlatformTools = "")
$ErrorActionPreference = "Stop"
$repo = Split-Path $PSScriptRoot -Parent
$inst = Join-Path $repo "installer"

foreach ($f in "pc\build\release\ScreenManager.exe", "pc\build\release\ScreenManager.apk", "installer\drivers\sudovda\SudoVDA.inf") {
    if (-not (Test-Path (Join-Path $repo $f))) { throw "missing $f (build-pc.ps1 / build-android.ps1 / build-driver.ps1)" }
}

if (-not $PlatformTools) {
    $sdk = $env:ANDROID_HOME
    if (-not $sdk) {
        $lp = Join-Path $repo "android\local.properties"
        if (Test-Path $lp) {
            $line = Select-String -Path $lp -Pattern '^sdk\.dir=(.*)$' | Select-Object -First 1
            if ($line) { $sdk = $line.Matches[0].Groups[1].Value -replace '\\\\', '\' -replace '\\:', ':' }
        }
    }
    if ($sdk) { $PlatformTools = Join-Path $sdk "platform-tools" }
}
$adbFiles = "adb.exe", "AdbWinApi.dll", "AdbWinUsbApi.dll"
foreach ($f in $adbFiles) { if (-not (Test-Path (Join-Path $PlatformTools $f))) { throw "adb not found in '$PlatformTools' (-PlatformTools)" } }
New-Item -ItemType Directory -Force (Join-Path $inst "adb") | Out-Null
foreach ($f in $adbFiles) { Copy-Item (Join-Path $PlatformTools $f) (Join-Path $inst "adb") -Force }
Copy-Item (Join-Path $PlatformTools "NOTICE.txt") (Join-Path $inst "adb") -Force -ErrorAction SilentlyContinue

$iscc = @(
    (Get-Command iscc.exe -ErrorAction SilentlyContinue).Source,
    "${env:ProgramFiles(x86)}\Inno Setup 6\ISCC.exe",
    "$env:ProgramFiles\Inno Setup 6\ISCC.exe",
    "$env:LOCALAPPDATA\Programs\Inno Setup 6\ISCC.exe"
) | Where-Object { $_ -and (Test-Path $_) } | Select-Object -First 1
if (-not $iscc) { throw "Inno Setup 6 not found (winget install JRSoftware.InnoSetup)" }

& $iscc /Q (Join-Path $inst "ScreenManager.iss")
if ($LASTEXITCODE -ne 0) { throw "iscc failed" }
Get-ChildItem (Join-Path $repo "dist\ScreenManager-*-setup.exe") | Sort-Object LastWriteTime | Select-Object -Last 1 |
    ForEach-Object { "{0} ({1:N1} MB)" -f $_.FullName, ($_.Length / 1MB) }
