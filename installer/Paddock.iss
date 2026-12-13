; Paddock installer (Inno Setup 6). Build with scripts/build-installer.ps1.
; Per-user install: no admin rights, no UAC prompt.

#ifndef AppVersion
  #define AppVersion "0.7.5"
#endif
#ifndef SourceDir
  #define SourceDir "..\build\bin\Release"
#endif

[Setup]
AppId={{6F3C2B8E-4D1A-4E7B-9C5F-2A8D7E1B3C40}
AppName=Paddock
AppVersion={#AppVersion}
AppVerName=Paddock {#AppVersion}
AppPublisher=Paddock
AppPublisherURL=https://github.com/bleze/Paddock
AppSupportURL=https://github.com/bleze/Paddock/issues
DefaultDirName={localappdata}\Programs\Paddock
DefaultGroupName=Paddock
DisableProgramGroupPage=yes
PrivilegesRequired=lowest
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0.17763
OutputDir=..\dist
OutputBaseFilename=Paddock-{#AppVersion}-setup
SetupIconFile=..\resources\paddock.ico
UninstallDisplayIcon={app}\Paddock.exe
UninstallDisplayName=Paddock
Compression=lzma2/max
SolidCompression=yes
WizardStyle=modern
CloseApplications=yes

[Languages]
Name: "english"; MessagesFile: "compiler:Default.isl"

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"

[Files]
; the app, Qt and the MSVC runtime; llama.cpp and models are downloaded by Paddock's own setup on first start
Source: "{#SourceDir}\*"; DestDir: "{app}"; Excludes: "*.pdb,*.ilk,vc_redist*.exe,*.running-old*.exe"; \
  Flags: ignoreversion recursesubdirs createallsubdirs
; licences: Paddock (MIT) and Qt (LGPL-3.0, which builds on GPL-3.0)
Source: "..\LICENSE"; DestDir: "{app}"; DestName: "LICENSE.txt"; Flags: ignoreversion
Source: "..\THIRD-PARTY-NOTICES.md"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\licenses\*.txt"; DestDir: "{app}\licenses"; Flags: ignoreversion

[Icons]
Name: "{autoprograms}\Paddock"; Filename: "{app}\Paddock.exe"
Name: "{autodesktop}\Paddock"; Filename: "{app}\Paddock.exe"; Tasks: desktopicon

[Registry]
; "Start Paddock when I sign in" writes this value; nothing is written on install, uninstall removes it
Root: HKCU; Subkey: "Software\Microsoft\Windows\CurrentVersion\Run"; ValueType: none; ValueName: "Paddock"; \
  Flags: uninsdeletevalue dontcreatekey

[Run]
Filename: "{app}\Paddock.exe"; Description: "{cm:LaunchProgram,Paddock}"; Flags: nowait postinstall skipifsilent
; Paddock's own updater runs this installer with /SILENT /RELAUNCH=1 after quitting, and expects it to start
; Paddock again; other silent installs (winget, scripts) don't
Filename: "{app}\Paddock.exe"; Flags: nowait; Check: RelaunchAfterUpdate

; Settings (%APPDATA%\Paddock), llama.cpp builds (%LOCALAPPDATA%\Paddock) and models are left in place on
; uninstall: they can be tens of gigabytes the user may want to keep.

[Code]
function RelaunchAfterUpdate: Boolean;
begin
  Result := ExpandConstant('{param:RELAUNCH|0}') = '1';
end;
