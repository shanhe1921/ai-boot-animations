; SPDX-License-Identifier: GPL-3.0-only
; Inno Setup 6 安装包配置，由 package-windows.ps1 传入宏参数编译：
;   /DAppVersion=2.0.0 /DSourceDir=... /DOutputDir=... /DOutputBaseFilename=... /DLicenseFile=... /DIconFile=...

#ifndef AppVersion
  #define AppVersion "2.0.0"
#endif
#ifndef SourceDir
  #define SourceDir "..\..\build\release\AuraStage-win-x64"
#endif
#ifndef OutputDir
  #define OutputDir "..\..\build\release"
#endif
#ifndef OutputBaseFilename
  #define OutputBaseFilename "AuraStage-2.0.0-windows-x64-setup"
#endif
#ifndef LicenseFile
  #define LicenseFile "..\..\LICENSE"
#endif
#ifndef IconFile
  #define IconFile "..\icons\Cat.ico"
#endif

#define AppName "AuraStage"
#define AppExeName "AuraStage.exe"
#define AppRunKeyName "AuraStage"

[Setup]
AppId={{8E9A3F42-5C21-4B8F-9D6E-3A7C1D8E2F05}
AppName={#AppName}
AppVersion={#AppVersion}
AppVerName={#AppName} {#AppVersion}
AppPublisher=ai-boot-animations
DefaultDirName={autopf}\AuraStage
DefaultGroupName={#AppName}
AllowNoIcons=yes
LicenseFile={#LicenseFile}
SetupIconFile={#IconFile}
UninstallDisplayIcon={app}\bin\{#AppExeName}
OutputDir={#OutputDir}
OutputBaseFilename={#OutputBaseFilename}
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
PrivilegesRequired=lowest
PrivilegesRequiredOverridesAllowed=dialog
Compression=lzma2/ultra64
SolidCompression=yes
WizardStyle=modern
CloseApplications=yes
CloseApplicationsFilter=*.exe
RestartApplications=no

[Languages]
Name: "english"; MessagesFile: "compiler:Default.isl"

[Tasks]
Name: "desktopicon"; Description: "Create a desktop shortcut / 创建桌面快捷方式"; GroupDescription: "Additional tasks / 附加选项:"
Name: "autostart"; Description: "Launch automatically at sign-in / 登录 Windows 时自动启动"; GroupDescription: "Additional tasks / 附加选项:"

[Files]
Source: "{#SourceDir}\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs

[Icons]
Name: "{group}\{#AppName}"; Filename: "{app}\bin\{#AppExeName}"
Name: "{group}\Uninstall {#AppName}"; Filename: "{uninstallexe}"
Name: "{autodesktop}\{#AppName}"; Filename: "{app}\bin\{#AppExeName}"; Tasks: desktopicon

[Registry]
; Matches desktop/main.cpp HKCU\...\Run entry so the in-app tray toggle stays in sync.
Root: HKCU; Subkey: "Software\Microsoft\Windows\CurrentVersion\Run"; ValueType: string; ValueName: "{#AppRunKeyName}"; ValueData: """{app}\bin\{#AppExeName}"" --quiet"; Flags: uninsdeletevalue; Tasks: autostart

[UninstallDelete]
; Keep user settings and downloaded videos in %APPDATA%\CodexAntigravityBootAnimation untouched.
Type: dirifempty; Name: "{app}\bin\assets"
Type: dirifempty; Name: "{app}\bin"
Type: dirifempty; Name: "{app}"

[Run]
Filename: "{app}\bin\{#AppExeName}"; Description: "Launch {#AppName} / 立即启动"; Flags: nowait postinstall skipifsilent
