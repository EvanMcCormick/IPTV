; Inno Setup script — built by scripts\package.ps1 (expects the staged tree in dist\stage).
#ifndef AppVersion
  #define AppVersion "1.0.0"
#endif
#define StageDir "..\dist\stage"

[Setup]
AppId={{6B7C2F4A-3E1D-4B8A-9C55-1F2E7A9D4C10}
AppName=IPTV Viewer
AppVersion={#AppVersion}
AppPublisher=IPTV Viewer
DefaultDirName={autopf}\IPTV Viewer
DefaultGroupName=IPTV Viewer
DisableProgramGroupPage=yes
; Per-user install by default: no admin prompt, and the bundled grabber can update its data.
PrivilegesRequired=lowest
PrivilegesRequiredOverridesAllowed=dialog
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
OutputDir=..\dist
OutputBaseFilename=IPTVViewer-Setup-{#AppVersion}
SetupIconFile=..\src\app\app.ico
UninstallDisplayIcon={app}\IPTVViewer.exe
Compression=lzma2/ultra64
SolidCompression=yes
LZMAUseSeparateProcess=yes
WizardStyle=modern
CloseApplications=yes

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"

[Files]
Source: "{#StageDir}\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs

[Icons]
Name: "{autoprograms}\IPTV Viewer"; Filename: "{app}\IPTVViewer.exe"
Name: "{autodesktop}\IPTV Viewer"; Filename: "{app}\IPTVViewer.exe"; Tasks: desktopicon

[Run]
Filename: "{app}\IPTVViewer.exe"; Description: "{cm:LaunchProgram,IPTV Viewer}"; Flags: nowait postinstall skipifsilent

[UninstallDelete]
Type: filesandordirs; Name: "{app}\epg"
