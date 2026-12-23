<#
.SYNOPSIS
Builds the SudoVDA virtual display driver from source, signs it with a ScreenManager certificate
and puts the package into installer\drivers\sudovda.

.DESCRIPTION
Needs Visual Studio with the "Windows Driver Kit" component, and the WDK (tested: VS 2026 + WDK 10.0.26100).
The signing certificate is created once in CurrentUser\My ("CN=ScreenManager Driver Signing") and reused.
Its private key never leaves the certificate store. Only sudovda.cer (the public part) is copied to the package;
the installer adds it to Root and TrustedPublisher on the target PC.

.PARAMETER Source
SudoVDA checkout (https://github.com/SudoMaker/SudoVDA). Default: ext\SudoVDA in the repository (git-ignored).
#>
param(
    [string]$Source = (Join-Path $PSScriptRoot "..\ext\SudoVDA"),
    [string]$Configuration = "Release"
)
$ErrorActionPreference = "Stop"
$repo = Split-Path $PSScriptRoot -Parent
$sln = Join-Path $Source "Virtual Display Driver (HDR)\SudoVDA.sln"
if (-not (Test-Path $sln)) { throw "SudoVDA sources not found: $sln (git clone https://github.com/SudoMaker/SudoVDA)" }

$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vs = & $vswhere -latest -products * -requires Component.Microsoft.Windows.DriverKit -property installationPath
if (-not $vs) { throw "Visual Studio with the 'Windows Driver Kit' component not found" }
$msbuild = Join-Path $vs "MSBuild\Current\Bin\amd64\MSBuild.exe"
$vsMajor = (& $vswhere -path $vs -property installationVersion).Split('.')[0]

$kits = "${env:ProgramFiles(x86)}\Windows Kits\10"
$wdkBuild = Get-ChildItem "$kits\build" -Directory | Sort-Object Name -Descending | Select-Object -First 1
$mbArgs = @($sln, "-p:Configuration=$Configuration", "-p:Platform=x64", "-p:SignMode=Off", "-m", "-nologo", "-v:m")
# WDK 10.0.26100 ships MSBuild tasks for VS 2022 (17.0) only; VS 2026 (18.0) loads them fine.
if (-not (Test-Path "$($wdkBuild.FullName)\bin\Microsoft.DriverKit.Build.Tasks.$vsMajor.0.dll")) {
    $have = Get-ChildItem "$($wdkBuild.FullName)\bin\Microsoft.DriverKit.Build.Tasks.*.0.dll" |
        Where-Object { $_.Name -match 'Tasks\.(\d+)\.0\.dll$' } | ForEach-Object { [int]$Matches[1] } |
        Sort-Object -Descending | Select-Object -First 1
    Write-Host "WDK has no build tasks for VS $vsMajor, using $have.0"
    $mbArgs += "-p:VisualStudioVersion=$have.0"
}
# Newer compilers warn (C6553) inside WDK's own UMDF 2.25 headers; the project builds with /WX.
$env:_CL_ = "/WX-"
& $msbuild @mbArgs
if ($LASTEXITCODE -ne 0) { throw "driver build failed" }
Remove-Item Env:_CL_

$pkg = Join-Path $Source "Virtual Display Driver (HDR)\x64\$Configuration\SudoVDA"
foreach ($f in "SudoVDA.dll", "SudoVDA.inf", "sudovda.cat") {
    if (-not (Test-Path "$pkg\$f")) { throw "missing $pkg\$f" }
}

$subject = "CN=ScreenManager Driver Signing"
$cert = Get-ChildItem Cert:\CurrentUser\My | Where-Object { $_.Subject -eq $subject -and $_.NotAfter -gt (Get-Date).AddDays(30) -and $_.HasPrivateKey } |
    Sort-Object NotAfter -Descending | Select-Object -First 1
if (-not $cert) {
    $cert = New-SelfSignedCertificate -Subject $subject -Type CodeSigningCert -CertStoreLocation Cert:\CurrentUser\My `
        -KeyAlgorithm RSA -KeyLength 3072 -HashAlgorithm SHA256 -KeyExportPolicy NonExportable -NotAfter (Get-Date).AddYears(10)
    Write-Host "created signing certificate $($cert.Thumbprint)"
}

$signtool = Get-ChildItem "$kits\bin\*\x64\signtool.exe" | Sort-Object FullName -Descending | Select-Object -First 1
if (-not $signtool) { throw "signtool.exe not found in $kits\bin" }
# The catalog covers the INF and the DLL; the DLL is signed too, as the loader checks it on its own.
& $signtool.FullName sign /fd SHA256 /sha1 $cert.Thumbprint /s My "$pkg\SudoVDA.dll" "$pkg\sudovda.cat"
if ($LASTEXITCODE -ne 0) { throw "signing failed" }

$out = Join-Path $repo "installer\drivers\sudovda"
New-Item -ItemType Directory -Force $out | Out-Null
Copy-Item "$pkg\SudoVDA.dll", "$pkg\SudoVDA.inf", "$pkg\sudovda.cat" $out -Force
Export-Certificate -Cert $cert -FilePath "$out\sudovda.cer" -Type CERT | Out-Null
$commit = (git -C $Source rev-parse --short HEAD) 2>$null
"SudoVDA $commit, built $(Get-Date -Format s), signed by $subject ($($cert.Thumbprint))" | Set-Content "$out\BUILD.txt" -Encoding utf8
Write-Host "driver package -> $out"
Get-ChildItem $out | Format-Table Name, Length
