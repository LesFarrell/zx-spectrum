; Build from the repository root with src\build.bat, then compile this script.
; Override the development version with ISCC.exe /DAppVersion=1.2.3 src\setup.iss.
#define AppName "ZX Spectrum Emulator"
#define AppExe "zx-spectrum.exe"
#define ReleaseDir "..\redist"
#ifndef AppVersion
    #define AppVersion "0.0.0"
#endif

[Setup]
AppId={{0AD95F04-E3BC-4468-B86E-F5546E739051}
AppName={#AppName}
AppVersion={#AppVersion}
DefaultDirName={localappdata}\Programs\{#AppName}
DefaultGroupName={#AppName}
DisableProgramGroupPage=yes
PrivilegesRequired=lowest
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
SetupIconFile=assets\zxspecemu.ico
UninstallDisplayIcon={app}\{#AppExe}
OutputDir=..\build\installer
OutputBaseFilename=zx-spectrum-setup
Compression=lzma2
SolidCompression=yes
WizardStyle=modern

[Tasks]
Name: desktopicon; Description: "Create a desktop shortcut"; Flags: unchecked

[Dirs]
; User-supplied NextZXOS files and SD card contents belong here.
Name: "{app}\nextzxos"; Flags: uninsneveruninstall
Name: "{app}\sdcard"; Flags: uninsneveruninstall

[Files]
Source: "{#ReleaseDir}\{#AppExe}"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#ReleaseDir}\Scintilla.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#ReleaseDir}\roms\*.rom"; DestDir: "{app}\roms"; Flags: ignoreversion
Source: "{#ReleaseDir}\roms\*.bin"; DestDir: "{app}\roms"; Flags: ignoreversion
Source: "{#ReleaseDir}\roms\Fuse-ROM-notices.txt"; DestDir: "{app}\roms"; Flags: ignoreversion
Source: "{#ReleaseDir}\roms\next\*"; DestDir: "{app}\roms\next"; Flags: ignoreversion
; Bundled Next boot SD template (renamed official cspect-next-1gb-fixed.img).
; It must exist at redist\nextzxos\zxspecemu-next-boot.img before compiling.
Source: "{#ReleaseDir}\nextzxos\zxspecemu-next-boot.img"; DestDir: "{app}\nextzxos"; Flags: ignoreversion
Source: "{#ReleaseDir}\help\*.html"; DestDir: "{app}\help"; Flags: ignoreversion
Source: "{#ReleaseDir}\help\help.css"; DestDir: "{app}\help"; Flags: ignoreversion
Source: "{#ReleaseDir}\help\search.js"; DestDir: "{app}\help"; Flags: ignoreversion
Source: "{#ReleaseDir}\help\search-index.js"; DestDir: "{app}\help"; Flags: ignoreversion
Source: "..\third_party\chips\LICENSE.txt"; DestDir: "{app}\licenses"; DestName: "chips-LICENSE.txt"; Flags: ignoreversion
Source: "..\third_party\scintilla\LICENSE.txt"; DestDir: "{app}\licenses"; DestName: "Scintilla-LICENSE.txt"; Flags: ignoreversion

[Icons]
Name: "{group}\{#AppName}"; Filename: "{app}\{#AppExe}"; WorkingDir: "{app}"
Name: "{group}\{#AppName} Help"; Filename: "{app}\help\start.html"
Name: "{autodesktop}\{#AppName}"; Filename: "{app}\{#AppExe}"; WorkingDir: "{app}"; Tasks: desktopicon

[Run]
Filename: "{app}\{#AppExe}"; Description: "Launch {#AppName}"; WorkingDir: "{app}"; Flags: nowait postinstall skipifsilent
