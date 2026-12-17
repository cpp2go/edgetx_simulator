; x64 installer for the Windows host.
;   & "$env:LOCALAPPDATA\Programs\Inno Setup 6\ISCC.exe" installer\edgetx_simulator.iss
; Output: build\dist\EdgeTX-Simulator-x64-setup.exe

#define MyAppName "EdgeTX 模拟器"
#define MyAppVersion "1.0.0"
#define MyAppExe "edgetx_simulator.exe"

[Setup]
AppId={{7E2A9C14-5B68-4F0D-9E31-8C4D6A1B2F70}
AppName={#MyAppName}
AppVersion={#MyAppVersion}
AppPublisher=OpenX-1
DefaultDirName={localappdata}\EdgeTX Simulator
DefaultGroupName={#MyAppName}
DisableProgramGroupPage=yes
OutputDir=..\build\dist
OutputBaseFilename=EdgeTX-Simulator-x64-setup
Compression=lzma2
SolidCompression=yes
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
UseSetupLdr=x64
PrivilegesRequired=lowest
MinVersion=10.0
WizardStyle=modern
SetupIconFile=..\resources\edgetx.ico
UninstallDisplayIcon={app}\{#MyAppExe}
CloseApplications=yes

[Languages]
Name: "chinesesimp"; MessagesFile: "ChineseSimplified.isl"

[Tasks]
Name: "desktopicon"; Description: "创建桌面快捷方式"; GroupDescription: "附加任务:"

[Files]
Source: "..\build\host\edgetx_simulator.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\build\host\libedgetx-tx16smk3-simulator.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\build\host\libgcc_s_seh-1.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\build\host\libstdc++-6.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\build\host\libwinpthread-1.dll"; DestDir: "{app}"; Flags: ignoreversion
; First install copies the card. Later installs leave an existing card alone,
; and uninstall does not delete it.
Source: "..\sdcard\*"; DestDir: "{app}\sdcard"; Flags: ignoreversion recursesubdirs createallsubdirs onlyifdoesntexist uninsneveruninstall

[Icons]
Name: "{autoprograms}\{#MyAppName}"; Filename: "{app}\{#MyAppExe}"
Name: "{autodesktop}\{#MyAppName}"; Filename: "{app}\{#MyAppExe}"; Tasks: desktopicon

[Run]
Filename: "{app}\{#MyAppExe}"; Description: "启动 {#MyAppName}"; Flags: nowait postinstall skipifsilent
