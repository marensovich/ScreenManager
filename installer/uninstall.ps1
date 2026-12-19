# TabDisplay: remove the service and program files (run as administrator).
#   powershell -ExecutionPolicy Bypass -File installer\uninstall.ps1 [-KeepData] [-RemoveDriver]
# -KeepData keeps %ProgramData%\TabDisplay (config.toml with per-tablet settings and test results, logs).
# -RemoveDriver also removes the SudoVDA device (leave it if Apollo or another program uses it).
param([switch]$KeepData, [switch]$RemoveDriver, [string]$Dest = "$env:ProgramFiles\TabDisplay")
$ErrorActionPreference = "Stop"

$exe = Join-Path $Dest "tabdisplayd.exe"
if (Test-Path $exe) {
    & $exe --uninstall --quiet
    Start-Sleep -Milliseconds 500
    & $exe --nv-profile off --quiet
    if ($LASTEXITCODE -ne 0) { Write-Warning "Профиль драйвера NVIDIA для TabDisplay не удалён (код $LASTEXITCODE)." }
    if ($RemoveDriver) {
        & $exe --driver-remove --quiet
        if ($LASTEXITCODE -eq 0) { Write-Host "Устройство SudoVDA удалено." } else { Write-Warning "SudoVDA удалить не удалось (код $LASTEXITCODE)." }
    }
}
# our private adb server would keep the files locked
Get-Process adb -ErrorAction SilentlyContinue | Where-Object { $_.Path -like "$Dest\*" } | Stop-Process -Force
if (Test-Path $Dest) { Remove-Item -Recurse -Force $Dest }
if (-not $KeepData) {
    $data = Join-Path $env:ProgramData "TabDisplay"
    if (Test-Path $data) { Remove-Item -Recurse -Force $data }
}
$msg = "TabDisplay удалён."
if ($KeepData) { $msg += " Настройки сохранены в %ProgramData%\TabDisplay." }
Write-Host $msg
