; Tormix's Windows installer (Inno Setup 6). Built by `cmake --build build-win --target installer`
; (cmake/WindowsInstaller.cmake), which passes:
;   Version  "0.6.3"                       (tormix --version)
;   Build    "273"
;   Stage    the folder `cmake --install` filled (tormix.exe, the C++ runtime, the licences)
;   Source   the repository (for the icon)
;   Out      where Tormix-<version>-Setup.exe goes
;
; Installs for the current user: no administrator prompt, into
; %LOCALAPPDATA%\Programs\Tormix, with a Start menu entry and an uninstaller in Settings. The
; user's settings (%APPDATA%\Tormix) stay when it's uninstalled.

#ifndef Version
  #error Run through cmake/WindowsInstaller.cmake
#endif

[Setup]
AppId={{6C0E3B7A-4E2D-4F5B-9A61-7D1F2C8B5E34}
AppName=Tormix
AppVersion={#Version}
AppVerName=Tormix {#Version}
VersionInfoVersion={#Version}.{#Build}
AppPublisher=Tormix
DefaultDirName={autopf}\Tormix
DefaultGroupName=Tormix
DisableProgramGroupPage=yes
PrivilegesRequired=lowest
PrivilegesRequiredOverridesAllowed=dialog
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0.17763
LicenseFile={#Stage}\LICENSE.txt
SetupIconFile={#Source}\design\logo\Tormix.ico
UninstallDisplayIcon={app}\tormix.exe
UninstallDisplayName=Tormix
OutputDir={#Out}
OutputBaseFilename=Tormix-{#Version}-Setup
Compression=lzma2/max
SolidCompression=yes
WizardStyle=modern
; Tormix may be running (it keeps running in the tray): ask it to close first.
CloseApplications=yes
RestartApplications=no

[Files]
Source: "{#Stage}\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs

[Icons]
; The app id is the one Tormix's notifications use (shell_win.cpp), so they show as Tormix's.
Name: "{autoprograms}\Tormix"; Filename: "{app}\tormix.exe"; AppUserModelID: "Tormix"
Name: "{autodesktop}\Tormix"; Filename: "{app}\tormix.exe"; AppUserModelID: "Tormix"; Tasks: desktopicon

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"; Flags: unchecked

[Run]
Filename: "{app}\tormix.exe"; Description: "{cm:LaunchProgram,Tormix}"; Flags: nowait postinstall skipifsilent

[UninstallRun]
; Tormix keeps running in the tray: close it before its files go.
Filename: "{sys}\taskkill.exe"; Parameters: "/im tormix.exe /f"; Flags: runhidden; RunOnceId: "StopTormix"

[Registry]
; What Tormix writes for itself: "Open at login" and its notifications' name and icon.
Root: HKCU; Subkey: "Software\Microsoft\Windows\CurrentVersion\Run"; ValueType: none; ValueName: "Tormix"; Flags: uninsdeletevalue dontcreatekey
Root: HKCU; Subkey: "Software\Classes\AppUserModelId\Tormix"; Flags: uninsdeletekey dontcreatekey
