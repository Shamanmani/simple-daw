; Inno Setup script for Simple DAW. Built by GitHub Actions (see .github/workflows/build.yml).
#ifndef AppVersion
  #define AppVersion "0.1.0"
#endif

[Setup]
AppId={{6B1B7C0E-5C1E-4B8E-9A55-3D2A4F6E9C11}
AppName=Simple DAW
AppVersion={#AppVersion}
AppPublisher=Naaman
DefaultDirName={autopf}\Simple DAW
DefaultGroupName=Simple DAW
DisableProgramGroupPage=yes
OutputDir=..\dist
OutputBaseFilename=SimpleDAW-Setup
Compression=lzma2
SolidCompression=yes
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
WizardStyle=modern
UninstallDisplayIcon={app}\Simple DAW.exe
PrivilegesRequired=lowest
PrivilegesRequiredOverridesAllowed=dialog
CloseApplications=yes
RestartApplications=no

[Tasks]
Name: "desktopicon"; Description: "Create a desktop shortcut"; GroupDescription: "Shortcuts:"
Name: "associate"; Description: "Open .sdaw project files with Simple DAW"; GroupDescription: "File types:"

[Files]
Source: "..\stage\Simple DAW.exe"; DestDir: "{app}"; Flags: ignoreversion

[Icons]
Name: "{group}\Simple DAW"; Filename: "{app}\Simple DAW.exe"
Name: "{autodesktop}\Simple DAW"; Filename: "{app}\Simple DAW.exe"; Tasks: desktopicon

[Registry]
Root: HKA; Subkey: "Software\Classes\.sdaw"; ValueType: string; ValueName: ""; ValueData: "SimpleDAW.Project"; Flags: uninsdeletevalue; Tasks: associate
Root: HKA; Subkey: "Software\Classes\SimpleDAW.Project"; ValueType: string; ValueName: ""; ValueData: "Simple DAW project"; Flags: uninsdeletekey; Tasks: associate
Root: HKA; Subkey: "Software\Classes\SimpleDAW.Project\shell\open\command"; ValueType: string; ValueName: ""; ValueData: """{app}\Simple DAW.exe"" ""%1"""; Tasks: associate

[Run]
Filename: "{app}\Simple DAW.exe"; Description: "Start Simple DAW"; Flags: nowait postinstall skipifsilent
; In-app update: the app starts this installer silently with /RELAUNCH=1 and expects to be reopened.
Filename: "{app}\Simple DAW.exe"; Flags: nowait; Check: ShouldRelaunch

[Code]
function ShouldRelaunch: Boolean;
begin
  Result := ExpandConstant('{param:RELAUNCH|0}') = '1';
end;
