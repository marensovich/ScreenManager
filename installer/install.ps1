# TabDisplay: install the PC part (run as administrator).
#
#   powershell -ExecutionPolicy Bypass -File installer\install.ps1 [-From pc\build\release] [-Adb <dir with adb.exe>]
#
# Copies tabdisplayd.exe + tabdisplay.apk (+ adb) to %ProgramFiles%\TabDisplay, registers and starts the service.
# The service runs as SYSTEM, so it cannot see the user's own Android SDK: adb is copied next to it.
# The virtual display driver (SudoVDA) is installed separately, see docs\setup.md.
param(
    [string]$From = "",
    [string]$Adb = "",
    [string]$Dest = "$env:ProgramFiles\TabDisplay"
)
$ErrorActionPreference = "Stop"

$id = [Security.Principal.WindowsIdentity]::GetCurrent()
if (-not ([Security.Principal.WindowsPrincipal]$id).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
    throw "Нужны права администратора: запустите PowerShell от имени администратора."
}

$root = Split-Path -Parent $PSScriptRoot
if (-not $From) { $From = Join-Path $root "pc\build\release" }
foreach ($f in @("tabdisplayd.exe", "tabdisplay.apk")) {
    if (-not (Test-Path (Join-Path $From $f))) { throw "Нет $f в $From — сначала соберите (tools\build-pc.ps1, tools\build-android.ps1)." }
}

# adb: explicit dir > ANDROID_HOME > user SDK > PATH
if (-not $Adb) {
    $cands = @()
    if ($env:ANDROID_HOME) { $cands += "$env:ANDROID_HOME\platform-tools" }
    if ($env:ANDROID_SDK_ROOT) { $cands += "$env:ANDROID_SDK_ROOT\platform-tools" }
    $cands += "$env:LOCALAPPDATA\Android\Sdk\platform-tools"
    $cmd = Get-Command adb.exe -ErrorAction SilentlyContinue
    if ($cmd) { $cands += (Split-Path $cmd.Source) }
    foreach ($c in $cands) { if (Test-Path "$c\adb.exe") { $Adb = $c; break } }
}
if (-not $Adb -or -not (Test-Path "$Adb\adb.exe")) {
    throw "adb.exe не найден. Установите Android Platform Tools и укажите -Adb <папка с adb.exe>."
}

$exe = Join-Path $Dest "tabdisplayd.exe"
if (Test-Path $exe) {
    Write-Host "Останавливаю установленную версию…"
    & $exe --uninstall --quiet | Out-Null
    Start-Sleep -Milliseconds 500
}

New-Item -ItemType Directory -Force $Dest, "$Dest\adb" | Out-Null
Copy-Item (Join-Path $From "tabdisplayd.exe"), (Join-Path $From "tabdisplay.apk") $Dest -Force
foreach ($f in @("adb.exe", "AdbWinApi.dll", "AdbWinUsbApi.dll")) {
    if (Test-Path "$Adb\$f") { Copy-Item "$Adb\$f" "$Dest\adb" -Force }
}
# the user's adb server (port 5037) and ours must be the same version, or they kill each other
Write-Host "adb: $Adb"

& $exe --install --quiet
if ($LASTEXITCODE -ne 0) { throw "Не удалось зарегистрировать службу (код $LASTEXITCODE). Подробности: %ProgramData%\TabDisplay\logs\app.log" }
Write-Host "Готово: служба TabDisplay установлена и запущена. Подключите планшет по USB (отладка по USB включена)."
