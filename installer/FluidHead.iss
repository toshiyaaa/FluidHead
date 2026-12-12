; FluidHead installer (Inno Setup 6). Built by scripts\package.ps1, which passes
; /DAppVersion=... /DAppLabel=... /DStageDir=... /DOutputDir=... and, when signing, /DSign and /Sfluidheadsign=...

#ifndef AppVersion
  #error AppVersion is not defined; build with scripts\package.ps1
#endif

#ifndef AppLabel
  #define AppLabel AppVersion
#endif

#define AppName "FluidHead"
#define AppPublisher "Fukuoka Shimin Hall Service, Inc."
#define AppURL "https://apps.fhs.co.jp/fluidhead/"
#define AppExeName "FluidHead.exe"

[Setup]
AppId={{B2D90E57-8C1A-4F36-A7E4-51C6D3F0982E}
AppName={#AppName}
AppVersion={#AppLabel}
AppVerName={#AppName} {#AppLabel}
AppPublisher={#AppPublisher}
AppPublisherURL={#AppURL}
AppSupportURL={#AppURL}
AppUpdatesURL={#AppURL}
AppCopyright=Copyright (C) 2026 TOSHIYA INOUE
VersionInfoVersion={#AppVersion}
VersionInfoCompany={#AppPublisher}
VersionInfoDescription={#AppName} Setup
DefaultDirName={autopf}\{#AppName}
DefaultGroupName={#AppName}
DisableProgramGroupPage=yes
UninstallDisplayIcon={app}\{#AppExeName}
UninstallDisplayName={#AppName}
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0.22000
PrivilegesRequired=admin
LicenseFile={#StageDir}\licenses\FluidHead-LICENSE-GPL-3.0.txt
OutputDir={#OutputDir}
OutputBaseFilename=FluidHead-{#AppLabel}-Setup
SetupIconFile=..\assets\icon\fluidhead.ico
SolidCompression=yes
Compression=lzma2/ultra64
WizardStyle=modern
CloseApplications=yes
ShowLanguageDialog=auto
#ifdef Sign
SignTool=fluidheadsign
SignedUninstaller=yes
#endif

[Languages]
Name: "english"; MessagesFile: "compiler:Default.isl"
Name: "japanese"; MessagesFile: "compiler:Languages\Japanese.isl"

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"; Flags: unchecked

[Files]
Source: "{#StageDir}\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs
Source: "..\samples\demo-en.fluidhead"; DestDir: "{app}\samples"; Flags: ignoreversion
Source: "..\samples\demo.fluidhead"; DestDir: "{app}\samples"; Flags: ignoreversion

[Icons]
Name: "{autoprograms}\{#AppName}"; Filename: "{app}\{#AppExeName}"
Name: "{autodesktop}\{#AppName}"; Filename: "{app}\{#AppExeName}"; Tasks: desktopicon

[Run]
Filename: "{app}\{#AppExeName}"; Description: "{cm:LaunchProgram,{#AppName}}"; Flags: nowait postinstall skipifsilent
