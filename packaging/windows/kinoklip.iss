; Inno Setup script of the Windows installer (built by .github/workflows/windows-build.yml):
;   ISCC.exe /DAppVersion=X.Y.Z /DSourceDir=dist\windows\Kinoklip-windows-x86_64 /DOutputDir=dist\windows kinoklip.iss
; Installs for the current user only (no administrator rights), adds a Start menu entry, opens .kkproj and
; .kinoklip files with Kinoklip and brings its own uninstaller.

#ifndef AppVersion
  #define AppVersion "0.0.0"
#endif
#ifndef SourceDir
  #define SourceDir "..\..\dist\windows\Kinoklip-windows-x86_64"
#endif
#ifndef OutputDir
  #define OutputDir "..\..\dist\windows"
#endif

; /DNightly: a program of its own, next to the normal version. It leaves the project files to that one.
#ifdef Nightly
  #define App "Kinoklip Nightly"
  #define Id "{{B2D7A6C4-0E3F-4C19-8E57-3A1C9D40F6E2}"
  #define Icon "kinoklip-nightly.ico"
#else
  #define App "Kinoklip"
  #define Id "{{6F0B3C1E-5D4A-4E55-9B6A-7B6C0F2A9A11}"
  #define Icon "kinoklip.ico"
#endif

[Setup]
AppId={#Id}
AppName={#App}
AppVersion={#AppVersion}
AppPublisher=Kinoklip
AppPublisherURL=https://github.com/SeniorMatt/kinoklip
DefaultDirName={autopf}\{#App}
DefaultGroupName={#App}
DisableProgramGroupPage=yes
PrivilegesRequired=lowest
PrivilegesRequiredOverridesAllowed=dialog
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
OutputDir={#OutputDir}
OutputBaseFilename=Kinoklip-windows-x86_64-setup
SetupIconFile={#Icon}
UninstallDisplayIcon={app}\bin\kinoklip.exe
UninstallDisplayName={#App}
LicenseFile={#SourceDir}\license.md
Compression=lzma2
SolidCompression=yes
ChangesAssociations=yes
WizardStyle=modern
VersionInfoVersion={#AppVersion}
VersionInfoProductName=Kinoklip
VersionInfoDescription=Kinoklip setup

[Tasks]
Name: "desktopicon"; Description: "Create a desktop shortcut"; Flags: unchecked
#ifndef Nightly
Name: "associate"; Description: "Open Kinoklip project files (.kkproj, .kinoklip) with Kinoklip"
#endif

[Files]
Source: "{#SourceDir}\*"; DestDir: "{app}"; Flags: recursesubdirs createallsubdirs ignoreversion

[Icons]
Name: "{autoprograms}\{#App}"; Filename: "{app}\bin\kinoklip.exe"; WorkingDir: "{app}\bin"
Name: "{autodesktop}\{#App}"; Filename: "{app}\bin\kinoklip.exe"; WorkingDir: "{app}\bin"; Tasks: desktopicon

#ifndef Nightly
[Registry]
Root: HKA; Subkey: "Software\Classes\.kkproj"; ValueType: string; ValueData: "Kinoklip.Project"; Flags: uninsdeletevalue; Tasks: associate
Root: HKA; Subkey: "Software\Classes\.kinoklip"; ValueType: string; ValueData: "Kinoklip.Project"; Flags: uninsdeletevalue; Tasks: associate
Root: HKA; Subkey: "Software\Classes\Kinoklip.Project"; ValueType: string; ValueData: "Kinoklip project"; Flags: uninsdeletekey; Tasks: associate
Root: HKA; Subkey: "Software\Classes\Kinoklip.Project\DefaultIcon"; ValueType: string; ValueData: "{app}\bin\kinoklip.exe,0"; Tasks: associate
Root: HKA; Subkey: "Software\Classes\Kinoklip.Project\shell\open\command"; ValueType: string; ValueData: """{app}\bin\kinoklip.exe"" ""%1"""; Tasks: associate
#endif

[Run]
Filename: "{app}\bin\kinoklip.exe"; Description: "Start {#App}"; Flags: nowait postinstall skipifsilent
