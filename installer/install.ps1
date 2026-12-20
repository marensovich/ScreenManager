# ScreenManager: install the PC part (run as administrator).
#
#   powershell -ExecutionPolicy Bypass -File installer\install.ps1 [-From pc\build\release] [-Adb <dir with adb.exe>]
#              [-Driver <dir with SudoVDA.inf>] [-TrustDriverCert] [-NoDriver]
#
# Copies ScreenManager.exe + ScreenManager.apk (+ adb) to %ProgramFiles%\ScreenManager, registers and starts the service.
# The service runs as SYSTEM, so it cannot see the user's own Android SDK: adb is copied next to it.
#
# Virtual display driver (SudoVDA): not shipped with ScreenManager. If it is not installed yet, the script installs it
# from -Driver, or from installer\drivers\sudovda, or from an Apollo installation (%ProgramFiles%\Apollo\drivers\sudovda).
# SudoVDA is signed with its own certificate (sudovda.cer); Windows loads the driver only if that certificate is
# trusted (Root + TrustedPublisher). The script shows it and asks first; -TrustDriverCert answers "yes" upfront.
param(
    [string]$From = "",
    [string]$Adb = "",
    [string]$Dest = "$env:ProgramFiles\ScreenManager",
    [string]$Driver = "",
    [switch]$TrustDriverCert,
    [switch]$NoDriver
)
$ErrorActionPreference = "Stop"

$id = [Security.Principal.WindowsIdentity]::GetCurrent()
if (-not ([Security.Principal.WindowsPrincipal]$id).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
    throw "Нужны права администратора: запустите PowerShell от имени администратора."
}

$root = Split-Path -Parent $PSScriptRoot
if (-not $From) { $From = Join-Path $root "pc\build\release" }
foreach ($f in @("ScreenManager.exe", "ScreenManager.apk")) {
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

$exe = Join-Path $Dest "ScreenManager.exe"
if (Test-Path $exe) {
    Write-Host "Останавливаю установленную версию…"
    & $exe --uninstall --quiet | Out-Null
    Start-Sleep -Milliseconds 500
}

New-Item -ItemType Directory -Force $Dest, "$Dest\adb" | Out-Null
Copy-Item (Join-Path $From "ScreenManager.exe"), (Join-Path $From "ScreenManager.apk") $Dest -Force
foreach ($f in @("adb.exe", "AdbWinApi.dll", "AdbWinUsbApi.dll")) {
    if (Test-Path "$Adb\$f") { Copy-Item "$Adb\$f" "$Dest\adb" -Force }
}
# the user's adb server (port 5037) and ours must be the same version, or they kill each other
Write-Host "adb: $Adb"

# ---- SudoVDA
function Install-SudoVda {
    & $exe --driver-status | Out-Null
    if ($LASTEXITCODE -eq 0 -and -not $Driver) { Write-Host "SudoVDA уже установлен."; return }
    $dirs = @()
    if ($Driver) { $dirs += $Driver }
    $dirs += (Join-Path $PSScriptRoot "drivers\sudovda"), "$env:ProgramFiles\Apollo\drivers\sudovda"
    $dir = $dirs | Where-Object { Test-Path (Join-Path $_ "SudoVDA.inf") } | Select-Object -First 1
    if (-not $dir) {
        if ($Driver) { throw "В $Driver нет SudoVDA.inf." }
        Write-Warning "Драйвер SudoVDA не найден (installer\drivers\sudovda или Apollo). Без него монитор не создаётся; см. docs\setup.md."
        return
    }
    Write-Host "SudoVDA: $dir"
    $cerPath = Join-Path $dir "sudovda.cer"
    if (Test-Path $cerPath) {
        $cer = New-Object System.Security.Cryptography.X509Certificates.X509Certificate2 $cerPath
        $trusted = Get-ChildItem Cert:\LocalMachine\TrustedPublisher | Where-Object Thumbprint -eq $cer.Thumbprint
        if (-not $trusted) {
            Write-Host "Сертификат драйвера: $($cer.Subject)"
            Write-Host "  отпечаток $($cer.Thumbprint), действует до $($cer.NotAfter.ToString('yyyy-MM-dd'))"
            Write-Host "  будет добавлен в доверенные корневые центры и доверенные издатели этого ПК."
            if (-not $TrustDriverCert) {
                $a = Read-Host "Доверять этому сертификату и установить драйвер? [y/N]"
                if ($a -notmatch '^(y|yes|д|да)$') { Write-Warning "Драйвер не установлен."; return }
            }
            Import-Certificate -FilePath $cerPath -CertStoreLocation Cert:\LocalMachine\Root | Out-Null
            Import-Certificate -FilePath $cerPath -CertStoreLocation Cert:\LocalMachine\TrustedPublisher | Out-Null
        }
    }
    & $exe --driver-install (Join-Path $dir "SudoVDA.inf") --quiet
    switch ($LASTEXITCODE) {
        0 { Write-Host "Драйвер SudoVDA установлен." }
        3 { Write-Warning "Драйвер SudoVDA установлен, Windows просит перезагрузку." }
        default { throw "Не удалось установить SudoVDA (код $LASTEXITCODE). Подробности: %ProgramData%\ScreenManager\logs\driver.log" }
    }
}
if (-not $NoDriver) { Install-SudoVda }

# NVENC at idle GPU clocks takes 7-10 ms per frame instead of ~2-3: "prefer maximum performance" for our exe only
& $exe --nv-profile on --quiet
if ($LASTEXITCODE -ne 0) { Write-Warning "Профиль драйвера NVIDIA не изменён (код $LASTEXITCODE): кодирование будет медленнее." }

& $exe --install --quiet
if ($LASTEXITCODE -ne 0) { throw "Не удалось зарегистрировать службу (код $LASTEXITCODE). Подробности: %ProgramData%\ScreenManager\logs\app.log" }
Write-Host "Готово: служба ScreenManager установлена и запущена. Подключите планшет по USB (отладка по USB включена)."
