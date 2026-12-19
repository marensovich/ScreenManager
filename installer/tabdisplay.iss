; TabDisplay installer (Inno Setup 6). Build: iscc installer\tabdisplay.iss
; Inputs: pc\build\release\{tabdisplayd.exe,tabdisplay.apk} and installer\adb\{adb.exe,AdbWinApi.dll,AdbWinUsbApi.dll}
; (copy adb from Android Platform Tools; it is not stored in the repository).
; Not built or tested in this environment (Inno Setup is not installed): see docs\status.md.

#define AppVersion "1.0.0"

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

[Files]
Source: "..\pc\build\release\tabdisplayd.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\pc\build\release\tabdisplay.apk"; DestDir: "{app}"; Flags: ignoreversion
Source: "adb\*"; DestDir: "{app}\adb"; Flags: ignoreversion

[Run]
Filename: "{app}\tabdisplayd.exe"; Parameters: "--install --quiet"; Flags: runhidden waituntilterminated; StatusMsg: "Регистрация службы…"

[UninstallRun]
Filename: "{app}\tabdisplayd.exe"; Parameters: "--uninstall --quiet"; Flags: runhidden waituntilterminated; RunOnceId: "RemoveService"
; only our own adb server (started from {app}\adb), never the user's
Filename: "powershell.exe"; Parameters: "-NoProfile -Command ""Get-Process adb -EA 0 | ? {{ $_.Path -like '{app}\*' } | Stop-Process -Force"""; Flags: runhidden; RunOnceId: "StopAdb"

[Code]
// Stop a running copy before files are replaced on upgrade.
function PrepareToInstall(var NeedsRestart: Boolean): String;
var
  rc: Integer;
begin
  if FileExists(ExpandConstant('{app}\tabdisplayd.exe')) then
    Exec(ExpandConstant('{app}\tabdisplayd.exe'), '--uninstall --quiet', '', SW_HIDE, ewWaitUntilTerminated, rc);
  Result := '';
end;
