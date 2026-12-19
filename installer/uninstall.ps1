# TabDisplay: remove the service and program files (run as administrator).
#   powershell -ExecutionPolicy Bypass -File installer\uninstall.ps1 [-KeepData]
# -KeepData keeps %ProgramData%\TabDisplay (config.toml with per-tablet settings and test results, logs).
param([switch]$KeepData, [string]$Dest = "$env:ProgramFiles\TabDisplay")
$ErrorActionPreference = "Stop"

$exe = Join-Path $Dest "tabdisplayd.exe"
if (Test-Path $exe) {
    & $exe --uninstall --quiet
    Start-Sleep -Milliseconds 500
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
