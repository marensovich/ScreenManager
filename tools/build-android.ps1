<#
.SYNOPSIS
  Builds the tablet app (release APK) and runs its unit tests (golden protocol vectors).
  The APK is copied next to ScreenManager.exe as ScreenManager.apk: the service installs/updates it over adb.
.PARAMETER SkipTests
  Build only.
#>
param([switch]$SkipTests)
$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
$android = Join-Path $root "android"

if (-not $env:ANDROID_HOME -and -not (Test-Path "$android\local.properties")) {
    foreach ($c in @("$env:LOCALAPPDATA\Android\Sdk", "D:\AndroidSDK", "C:\Android\Sdk")) {
        if (Test-Path "$c\platforms") { $env:ANDROID_HOME = $c; break }
    }
}

# The JDK creates an AF_UNIX socket for its internal pipe in %TEMP%. Where %TEMP% is redirected or virtualized
# (packaged-app containers, some sandboxes) connect() fails with "Unable to establish loopback connection".
# A directory inside the project avoids that.
$jtmp = Join-Path $android ".gradle\jtmp"
New-Item -ItemType Directory -Force $jtmp | Out-Null
$env:JAVA_TOOL_OPTIONS = "-Djdk.net.unixdomain.tmpdir=$jtmp"

Push-Location $android
try {
    $tasks = @("assembleRelease")
    if (-not $SkipTests) { $tasks = @("testDebugUnitTest") + $tasks }
    & .\gradlew.bat --no-daemon @tasks
    if ($LASTEXITCODE -ne 0) { throw "gradle failed ($LASTEXITCODE)" }
} finally {
    Pop-Location
}

$apk = Join-Path $android "app\build\outputs\apk\release\app-release.apk"
foreach ($dir in @("pc\build\release", "pc\build\debug")) {
    $d = Join-Path $root $dir
    if (Test-Path $d) { Copy-Item $apk (Join-Path $d "ScreenManager.apk") -Force; Write-Host "APK -> $d\ScreenManager.apk" }
}
Write-Host "APK: $apk ($([math]::Round((Get-Item $apk).Length / 1KB)) KB)"
