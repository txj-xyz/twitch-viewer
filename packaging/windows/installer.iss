; Inno Setup script for the Windows installer. The release workflow runs:
;   iscc /DAppVersion=0.1.0 /DBuildDir=<folder from build-windows.sh> /DOutputDir=<dir> installer.iss
; Installs for the current user by default (no administrator prompt); "all users" can be picked in the dialog.

#ifndef AppVersion
  #error Pass /DAppVersion=x.y.z
#endif
#ifndef BuildDir
  #error Pass /DBuildDir=<folder made by build-windows.sh>
#endif
#ifndef OutputDir
  #define OutputDir "."
#endif

[Setup]
AppId={{9AD67B5F-A149-473E-B0E7-2B7D3DFB0706}
AppName=Twitch Viewer
AppVersion={#AppVersion}
AppVerName=Twitch Viewer {#AppVersion}
AppPublisher=txj-xyz
AppPublisherURL=https://github.com/txj-xyz/twitch-viewer
AppSupportURL=https://github.com/txj-xyz/twitch-viewer/issues
AppUpdatesURL=https://github.com/txj-xyz/twitch-viewer/releases
DefaultDirName={autopf}\Twitch Viewer
DefaultGroupName=Twitch Viewer
DisableProgramGroupPage=yes
PrivilegesRequired=lowest
PrivilegesRequiredOverridesAllowed=dialog
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0
LicenseFile=..\..\LICENSE
SetupIconFile=twitch-viewer.ico
UninstallDisplayIcon={app}\twitch-viewer.exe
UninstallDisplayName=Twitch Viewer
OutputDir={#OutputDir}
OutputBaseFilename=twitch-viewer-{#AppVersion}-windows-x64-setup
Compression=lzma2/max
SolidCompression=yes
WizardStyle=modern
CloseApplications=yes

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"; Flags: unchecked

[InstallDelete]
; DLL names change between versions (libavcodec-61.dll -> -62.dll ...): start from a clean folder on upgrade.
Type: files; Name: "{app}\*.dll"

[Files]
Source: "{#BuildDir}\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs

[Icons]
Name: "{autoprograms}\Twitch Viewer"; Filename: "{app}\twitch-viewer.exe"
Name: "{autodesktop}\Twitch Viewer"; Filename: "{app}\twitch-viewer.exe"; Tasks: desktopicon

[Run]
Filename: "{app}\twitch-viewer.exe"; Description: "{cm:LaunchProgram,Twitch Viewer}"; Flags: nowait postinstall skipifsilent
