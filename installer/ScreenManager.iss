; ScreenManager installer (Inno Setup 6). Build: powershell -File tools\build-installer.ps1
; (it copies adb from Android Platform Tools into installer\adb and runs iscc).
; Inputs:
;   pc\build\release\ScreenManager.exe, ScreenManager.apk  (tools\build-pc.ps1, tools\build-android.ps1)
;   installer\adb\{adb.exe,AdbWinApi.dll,AdbWinUsbApi.dll}  (Android Platform Tools)
;   installer\drivers\sudovda\                              (tools\build-driver.ps1: SudoVDA signed with our cert)
;
; What the setup does:
;   - SudoVDA virtual display driver: its certificate (sudovda.cer) goes to Root + TrustedPublisher, then the driver
;     is installed (no separate step to opt into: without it there is no monitor). ADB over USB needs no driver:
;     Android 11+ tablets announce WinUSB themselves and Windows binds its own winusb.inf.
;   - Service "ScreenManager" (SYSTEM): starts with Windows if the user keeps the "autostart" box, otherwise on
;     demand from the Start-menu shortcut.
;   - The tablet app is not installed here: the service installs/updates it over ADB when a tablet is plugged in.
;   - NVIDIA driver profile: maximum performance for ScreenManager.exe (NVENC is 3x slower at idle clocks).

#define AppVersion "1.1.0"
#define DriverDir "drivers\sudovda"
#if !FileExists(AddBackslash(SourcePath) + DriverDir + "\SudoVDA.inf")
  #error "installer\drivers\sudovda is missing: run tools\build-driver.ps1"
#endif
#if !FileExists(AddBackslash(SourcePath) + "adb\adb.exe")
  #error "installer\adb\adb.exe is missing: run tools\build-installer.ps1 (copies it from platform-tools)"
#endif

[Setup]
AppId={{6F3C2E61-9C1B-4C7A-9E0A-2B7D5A1F4C11}
AppName=ScreenManager
AppVersion={#AppVersion}
AppVerName=ScreenManager {#AppVersion}
AppPublisher=ScreenManager
VersionInfoVersion={#AppVersion}
VersionInfoProductName=ScreenManager
DefaultDirName={autopf}\ScreenManager
DefaultGroupName=ScreenManager
DisableProgramGroupPage=yes
DisableDirPage=auto
PrivilegesRequired=admin
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0.19041
OutputDir=..\dist
OutputBaseFilename=ScreenManager-{#AppVersion}-setup
Compression=lzma2/max
SolidCompression=yes
WizardStyle=modern
SetupIconFile=..\pc\res\ScreenManager.ico
WizardImageFile=wizard.bmp
WizardSmallImageFile=wizard-small.bmp
UninstallDisplayIcon={app}\ScreenManager.exe
UninstallDisplayName=ScreenManager
CloseApplications=no

[Languages]
Name: "ru"; MessagesFile: "compiler:Languages\Russian.isl"

[Messages]
ru.WelcomeLabel2=Будет установлен ScreenManager {#AppVersion}: планшет Android, подключённый по USB, станет вторым монитором этого ПК.%n%nВместе с программой ставятся драйвер виртуального монитора и служба. Приложение на планшет установится само при первом подключении (нужна включённая отладка по USB).

[Tasks]
Name: "autostart"; Description: "Запускать ScreenManager вместе с Windows"; GroupDescription: "Запуск:"
Name: "desktopicon"; Description: "Значок на рабочем столе"; GroupDescription: "Ярлыки:"; Flags: unchecked

[Files]
Source: "..\pc\build\release\ScreenManager.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\pc\build\release\ScreenManager.apk"; DestDir: "{app}"; Flags: ignoreversion
Source: "adb\*"; DestDir: "{app}\adb"; Flags: ignoreversion
Source: "{#DriverDir}\*"; DestDir: "{app}\drivers\sudovda"; Flags: ignoreversion

[Icons]
Name: "{autoprograms}\ScreenManager"; Filename: "{app}\ScreenManager.exe"; Comment: "Планшет как второй монитор"
Name: "{autodesktop}\ScreenManager"; Filename: "{app}\ScreenManager.exe"; Tasks: desktopicon

[Run]
Filename: "{sys}\certutil.exe"; Parameters: "-addstore -f Root ""{app}\drivers\sudovda\sudovda.cer"""; Flags: runhidden waituntilterminated; StatusMsg: "Сертификат драйвера…"
Filename: "{sys}\certutil.exe"; Parameters: "-addstore -f TrustedPublisher ""{app}\drivers\sudovda\sudovda.cer"""; Flags: runhidden waituntilterminated
Filename: "{app}\ScreenManager.exe"; Parameters: "--driver-install ""{app}\drivers\sudovda\SudoVDA.inf"" --quiet"; Flags: runhidden waituntilterminated; StatusMsg: "Установка драйвера виртуального монитора…"
Filename: "{app}\ScreenManager.exe"; Parameters: "--nv-profile on --quiet"; Flags: runhidden waituntilterminated; StatusMsg: "Профиль драйвера NVIDIA…"
Filename: "{app}\ScreenManager.exe"; Parameters: "--install --quiet"; Flags: runhidden waituntilterminated; Tasks: autostart; StatusMsg: "Регистрация и запуск службы…"
Filename: "{app}\ScreenManager.exe"; Parameters: "--install --no-autostart --quiet"; Flags: runhidden waituntilterminated; Tasks: not autostart; StatusMsg: "Регистрация и запуск службы…"
Filename: "{app}\ScreenManager.exe"; Description: "Открыть ScreenManager"; Flags: postinstall nowait skipifsilent runasoriginaluser

[UninstallRun]
Filename: "{app}\ScreenManager.exe"; Parameters: "--uninstall --quiet"; Flags: runhidden waituntilterminated; RunOnceId: "RemoveService"
Filename: "{app}\ScreenManager.exe"; Parameters: "--nv-profile off --quiet"; Flags: runhidden waituntilterminated; RunOnceId: "RemoveNvProfile"
; the virtual monitor device: kept if Apollo (which uses the same SudoVDA device) is installed
Filename: "{app}\ScreenManager.exe"; Parameters: "--driver-remove --quiet"; Flags: runhidden waituntilterminated; RunOnceId: "RemoveDriver"; Check: not ApolloInstalled
Filename: "{sys}\WindowsPowerShell\v1.0\powershell.exe"; Parameters: "-NoProfile -Command ""foreach ($s in 'Root','TrustedPublisher') {{ Get-ChildItem Cert:\LocalMachine\$s | ? Subject -eq 'CN=ScreenManager Driver Signing' | Remove-Item }"""; Flags: runhidden waituntilterminated; RunOnceId: "RemoveCert"; Check: not ApolloInstalled
; only our own adb server (started from {app}\adb), never the user's
Filename: "{sys}\WindowsPowerShell\v1.0\powershell.exe"; Parameters: "-NoProfile -Command ""Get-Process adb -EA 0 | ? {{ $_.Path -like '{app}\*' } | Stop-Process -Force"""; Flags: runhidden waituntilterminated; RunOnceId: "StopAdb"

[UninstallDelete]
Type: filesandordirs; Name: "{app}\adb"

[Code]
function ApolloInstalled: Boolean;
begin
  Result := DirExists(ExpandConstant('{commonpf}\Apollo\drivers\sudovda'));
end;

// Stop the running copy (service + worker) before its files are replaced on upgrade.
function PrepareToInstall(var NeedsRestart: Boolean): String;
var
  rc: Integer;
begin
  if FileExists(ExpandConstant('{app}\ScreenManager.exe')) then
    Exec(ExpandConstant('{app}\ScreenManager.exe'), '--uninstall --quiet', '', SW_HIDE, ewWaitUntilTerminated, rc);
  // the adb server started by the service outlives it and keeps adb.exe locked; only ours, never the user's
  Exec(ExpandConstant('{sys}\WindowsPowerShell\v1.0\powershell.exe'),
    '-NoProfile -Command "Get-Process adb -EA 0 | ? { $_.Path -like ''' + ExpandConstant('{app}') + '\*'' } | Stop-Process -Force -PassThru | Wait-Process -Timeout 10"',
    '', SW_HIDE, ewWaitUntilTerminated, rc);
  Result := '';
end;

// Autostart box: on a fresh install checked, on an upgrade as the user left it in the settings window
// (config.toml is the source of truth; Inno's own memory of the last setup may be stale).
var
  AutostartChecked: Boolean;

procedure CurPageChanged(CurPageID: Integer);
var
  cfg: AnsiString;
begin
  { silent setup: /TASKS or /MERGETASKS on the command line decide (CurPageChanged runs there too) }
  if (CurPageID = wpSelectTasks) and not AutostartChecked and not WizardSilent then begin
    AutostartChecked := True;
    if LoadStringFromFile(ExpandConstant('{commonappdata}\ScreenManager\config.toml'), cfg) then
      if Pos('autostart = false', cfg) > 0 then
        WizardSelectTasks('!autostart')
      else if Pos('autostart = true', cfg) > 0 then
        WizardSelectTasks('autostart');
  end;
end;

// The driver is not optional: say so if Windows refused it (a reboot usually helps).
procedure CurStepChanged(CurStep: TSetupStep);
var
  rc: Integer;
begin
  if CurStep = ssPostInstall then
    if Exec(ExpandConstant('{app}\ScreenManager.exe'), '--driver-status', '', SW_HIDE, ewWaitUntilTerminated, rc) and (rc <> 0) then
      if not WizardSilent then
        MsgBox('Драйвер виртуального монитора не запустился. Перезагрузите компьютер; если не поможет — откройте ScreenManager → Диагностика → Отчёт для отладки.', mbInformation, MB_OK);
end;
