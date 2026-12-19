; TabDisplay installer (Inno Setup 6). Build: iscc installer\tabdisplay.iss
; Inputs: pc\build\release\{tabdisplayd.exe,tabdisplay.apk} and installer\adb\{adb.exe,AdbWinApi.dll,AdbWinUsbApi.dll}
; (copy adb from Android Platform Tools; it is not stored in the repository).
; Optional: installer\drivers\sudovda\ with the SudoVDA driver package (SudoVDA.inf, .cat, .dll, sudovda.cer — e.g.
; from %ProgramFiles%\Apollo\drivers\sudovda). If present, the "SudoVDA" task installs it; if not, the setup only
; checks whether the driver is there and says how to get it.
; Not built or tested in this environment (Inno Setup is not installed): see docs\status.md.

#define AppVersion "1.0.0"
#if FileExists(AddBackslash(SourcePath) + "drivers\sudovda\SudoVDA.inf")
  #define WithDriver
#endif

[Setup]
AppId={{6F3C2E61-9C1B-4C7A-9E0A-2B7D5A1F4C11}
AppName=TabDisplay
AppVersion={#AppVersion}
AppPublisher=TabDisplay
DefaultDirName={autopf}\TabDisplay
DisableProgramGroupPage=yes
PrivilegesRequired=admin
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
OutputDir=..\dist
OutputBaseFilename=TabDisplay-{#AppVersion}-setup
Compression=lzma2
SolidCompression=yes
UninstallDisplayIcon={app}\tabdisplayd.exe

[Languages]
Name: "ru"; MessagesFile: "compiler:Languages\Russian.isl"

#ifdef WithDriver
[Tasks]
Name: "sudovda"; Description: "Установить драйвер виртуального монитора SudoVDA (сертификат sudovda.cer будет добавлен в доверенные)"; Check: not DriverInstalled
#endif

[Files]
Source: "..\pc\build\release\tabdisplayd.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\pc\build\release\tabdisplay.apk"; DestDir: "{app}"; Flags: ignoreversion
Source: "adb\*"; DestDir: "{app}\adb"; Flags: ignoreversion
#ifdef WithDriver
Source: "drivers\sudovda\*"; DestDir: "{app}\drivers\sudovda"; Flags: ignoreversion
#endif

[Run]
#ifdef WithDriver
Filename: "certutil.exe"; Parameters: "-addstore -f Root ""{app}\drivers\sudovda\sudovda.cer"""; Flags: runhidden waituntilterminated; Tasks: sudovda; StatusMsg: "Сертификат драйвера…"
Filename: "certutil.exe"; Parameters: "-addstore -f TrustedPublisher ""{app}\drivers\sudovda\sudovda.cer"""; Flags: runhidden waituntilterminated; Tasks: sudovda
Filename: "{app}\tabdisplayd.exe"; Parameters: "--driver-install ""{app}\drivers\sudovda\SudoVDA.inf"" --quiet"; Flags: runhidden waituntilterminated; Tasks: sudovda; StatusMsg: "Установка драйвера SudoVDA…"
#endif
Filename: "{app}\tabdisplayd.exe"; Parameters: "--nv-profile on --quiet"; Flags: runhidden waituntilterminated; StatusMsg: "Профиль драйвера NVIDIA…"
Filename: "{app}\tabdisplayd.exe"; Parameters: "--install --quiet"; Flags: runhidden waituntilterminated; StatusMsg: "Регистрация службы…"

[UninstallRun]
Filename: "{app}\tabdisplayd.exe"; Parameters: "--uninstall --quiet"; Flags: runhidden waituntilterminated; RunOnceId: "RemoveService"
Filename: "{app}\tabdisplayd.exe"; Parameters: "--nv-profile off --quiet"; Flags: runhidden waituntilterminated; RunOnceId: "RemoveNvProfile"
; only our own adb server (started from {app}\adb), never the user's
Filename: "powershell.exe"; Parameters: "-NoProfile -Command ""Get-Process adb -EA 0 | ? {{ $_.Path -like '{app}\*' } | Stop-Process -Force"""; Flags: runhidden; RunOnceId: "StopAdb"

[Code]
function DriverInstalled: Boolean;
var
  rc: Integer;
begin
  { tabdisplayd is not extracted yet when tasks are shown: the installed copy (upgrade) is asked if present }
  Result := False;
  if FileExists(ExpandConstant('{app}\tabdisplayd.exe')) then
    if Exec(ExpandConstant('{app}\tabdisplayd.exe'), '--driver-status', '', SW_HIDE, ewWaitUntilTerminated, rc) then
      Result := rc = 0;
end;

// Stop a running copy before files are replaced on upgrade.
function PrepareToInstall(var NeedsRestart: Boolean): String;
var
  rc: Integer;
begin
  if FileExists(ExpandConstant('{app}\tabdisplayd.exe')) then
    Exec(ExpandConstant('{app}\tabdisplayd.exe'), '--uninstall --quiet', '', SW_HIDE, ewWaitUntilTerminated, rc);
  Result := '';
end;

// After installation: no virtual monitor without the driver, say so once.
procedure CurStepChanged(CurStep: TSetupStep);
var
  rc: Integer;
begin
  if CurStep = ssPostInstall then
    if Exec(ExpandConstant('{app}\tabdisplayd.exe'), '--driver-status', '', SW_HIDE, ewWaitUntilTerminated, rc) and (rc <> 0) then
      if not WizardSilent then
        MsgBox('Драйвер виртуального монитора SudoVDA не установлен. Без него TabDisplay не может создать монитор.' + #13#10 +
               'Как установить: docs\setup.md (раздел «Драйвер виртуального монитора»).', mbInformation, MB_OK);
end;
