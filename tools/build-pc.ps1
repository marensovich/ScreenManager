<#
.SYNOPSIS
  Builds the PC part (ScreenManager.exe + unit tests) with MSVC + Ninja from the Visual Studio install.
.PARAMETER Preset
  release | debug | core-only
.PARAMETER Test
  Run unit tests after building.
#>
param(
    [string]$Preset = "release",
    [switch]$Test
)
$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
$pc = Join-Path $root "pc"

function Import-VsEnv {
    if (Get-Command cl.exe -ErrorAction SilentlyContinue) { return }
    $vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
    $vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    if (-not $vs) { throw "Visual Studio with C++ tools not found" }
    $vcvars = Join-Path $vs "VC\Auxiliary\Build\vcvars64.bat"
    $env:PATH = "$(Split-Path $vswhere);$env:PATH"   # vcvars itself calls vswhere
    $envDump = cmd /c "`"$vcvars`" >nul 2>nul && set"
    foreach ($line in $envDump) {
        if ($line -match '^([^=]+)=(.*)$') { Set-Item -Path "env:$($Matches[1])" -Value $Matches[2] }
    }
    # CMake + Ninja bundled with VS
    $cm = Join-Path $vs "Common7\IDE\CommonExtensions\Microsoft\CMake"
    $env:PATH = "$cm\CMake\bin;$cm\Ninja;$env:PATH"
}

Import-VsEnv
Push-Location $pc
try {
    cmake --preset $Preset
    if ($LASTEXITCODE) { throw "configure failed" }
    $env:VSLANG = "1033"  # English compiler messages (console code page safe)
    cmake --build --preset $Preset -- -k 0
    if ($LASTEXITCODE) { throw "build failed" }
    if ($Test) {
        & (Join-Path $pc "build\$Preset\td_tests.exe")
        if ($LASTEXITCODE) { throw "tests failed" }
    }
} finally { Pop-Location }
