; Teams-to-HDMIOutput-Tool installer (Inno Setup 7, also works with 6.3+)
; Built by build.cmd. Manually:
;   ISCC.exe /DAppVersion=0.5.0 /DSourceDir=..\dist\stage /DOutDir=..\releases\0.5.0 installer\Teams-to-HDMIOutput-Tool.iss

#ifndef AppVersion
  #define AppVersion "0.5.0"
#endif
#ifndef SourceDir
  #define SourceDir "..\dist\stage"
#endif
#ifndef OutDir
  #define OutDir "..\dist"
#endif
#define AppName "Teams-to-HDMIOutput-Tool"
#define AppExe "Teams-to-HDMIOutput-Tool.exe"
#define DeviceDll "TeamsHdmiOutputDevice.dll"
#define AppUrl "https://www.habster.ch/Teams-to-HDMIOutput-Tool/"

[Setup]
AppId={{5B8E2F41-7C3A-4D96-9E15-2A7F0C6B4D83}
AppName={#AppName}
AppVersion={#AppVersion}
AppPublisher=Reto Haberthür
AppCopyright=Copyright (c) 2026 Reto Haberthür
AppPublisherURL={#AppUrl}
AppSupportURL={#AppUrl}
AppUpdatesURL={#AppUrl}
AppComments=Offers the HDMI outputs of this PC to Microsoft Teams as video hardware outputs
VersionInfoVersion={#AppVersion}
DefaultDirName={autopf}\{#AppName}
DefaultGroupName={#AppName}
DisableProgramGroupPage=yes
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
PrivilegesRequired=admin
MinVersion=10.0.17763
WizardStyle=modern
ShowLanguageDialog=yes
UsePreviousLanguage=no
SetupIconFile=..\resources\teams-hdmi-output.ico
UninstallDisplayIcon={app}\{#AppExe}
UninstallDisplayName={#AppName} {#AppVersion}
; Licence page with "I accept / I do not accept" radio buttons
LicenseFile=License.rtf
OutputDir={#OutDir}
OutputBaseFilename=Teams-to-HDMIOutput-Tool-{#AppVersion}
Compression=lzma2/max
SolidCompression=yes
; Teams has the virtual device loaded while it runs: the Restart Manager offers to close it
CloseApplications=yes
RestartApplications=no

[Languages]
Name: "en"; MessagesFile: "compiler:Default.isl"
Name: "de"; MessagesFile: "compiler:Languages\German.isl"

[CustomMessages]
en.StartMenuIcon=Create a &Start menu entry
de.StartMenuIcon=Eintrag im &Startmenü erstellen
en.Licences=Licence
de.Licences=Lizenz
en.Website=Version archive and manual
de.Website=Versionsarchiv und Handbuch
en.TeamsRestart=Restart Microsoft Teams after the installation so that it finds the HDMI outputs.
de.TeamsRestart=Microsoft Teams nach der Installation neu starten, damit es die HDMI-Ausgänge findet.

[Tasks]
; Default: only the Start menu entry is selected
Name: "startmenuicon"; Description: "{cm:StartMenuIcon}"; GroupDescription: "{cm:AdditionalIcons}"
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"; Flags: unchecked

[Dirs]
; diagnostic log of the virtual device, written from the Teams process of any user
Name: "{commonappdata}\Teams-to-HDMIOutput-Tool\logs"; Permissions: users-modify

[Files]
Source: "{#SourceDir}\*"; Excludes: "{#DeviceDll}"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs
; the virtual device, registered as COM server (DllRegisterServer). When Blackmagic Desktop Video is
; installed, the DLL keeps its registration, passes its devices through to Teams and gives the classes
; back to Desktop Video on uninstall (DllUnregisterServer).
Source: "{#SourceDir}\{#DeviceDll}"; DestDir: "{app}"; Flags: ignoreversion restartreplace uninsrestartdelete regserver

[Icons]
Name: "{group}\{#AppName}"; Filename: "{app}\{#AppExe}"; Tasks: startmenuicon
Name: "{group}\{cm:Licences}"; Filename: "{app}\LICENSE.txt"; Tasks: startmenuicon
Name: "{group}\{cm:Website}"; Filename: "{#AppUrl}"; Tasks: startmenuicon
Name: "{group}\{cm:UninstallProgram,{#AppName}}"; Filename: "{uninstallexe}"; Tasks: startmenuicon
Name: "{autodesktop}\{#AppName}"; Filename: "{app}\{#AppExe}"; Tasks: desktopicon

[INI]
; Installer language = default program language (until changed in the program settings)
Filename: "{app}\defaults.ini"; Section: "General"; Key: "language"; String: "{language}"; Flags: uninsdeletesection

[Registry]
Root: HKLM64; Subkey: "Software\Teams-to-HDMIOutput-Tool"; ValueType: string; ValueName: "InstallDir"; ValueData: "{app}"; Flags: uninsdeletekey
; autostart entry of the program (set in its settings) is removed on uninstall
Root: HKCU; Subkey: "Software\Microsoft\Windows\CurrentVersion\Run"; ValueType: none; ValueName: "Teams-to-HDMIOutput-Tool"; Flags: uninsdeletevalue dontcreatekey

[Run]
Filename: "{app}\{#AppExe}"; Description: "{cm:LaunchProgram,{#AppName}}"; Flags: nowait postinstall skipifsilent

[UninstallDelete]
Type: filesandordirs; Name: "{commonappdata}\Teams-to-HDMIOutput-Tool"

[Code]
procedure CurStepChanged(CurStep: TSetupStep);
begin
  if (CurStep = ssPostInstall) and not WizardSilent then
    MsgBox(CustomMessage('TeamsRestart'), mbInformation, MB_OK);
end;
