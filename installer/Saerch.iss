; Saerch installer (Inno Setup 6). Build it with .\make-installer.ps1, which builds Saerch first.
; Installs for the current user only (no admin prompt) into %LOCALAPPDATA%\Programs\Saerch.

#define AppName "Saerch"
#define AppVersion "0.2.0"
#define AppExe "Saerch.exe"

[Setup]
AppId={{6F2B7A4E-3C1D-4E8B-9A57-5AE7C0D4B9F1}
AppName={#AppName}
AppVersion={#AppVersion}
AppVerName={#AppName} {#AppVersion}
AppPublisher=Amith-John
AppPublisherURL=https://github.com/Amith-John/Saerch
AppSupportURL=https://github.com/Amith-John/Saerch/issues
AppUpdatesURL=https://github.com/Amith-John/Saerch/releases
DefaultDirName={localappdata}\Programs\{#AppName}
DisableProgramGroupPage=yes
DisableDirPage=auto
PrivilegesRequired=lowest
OutputDir=..\build\installer
OutputBaseFilename=Saerch-Setup
SetupIconFile=..\src\app.ico
UninstallDisplayIcon={app}\{#AppExe}
UninstallDisplayName={#AppName}
Compression=lzma2/max
SolidCompression=yes
WizardStyle=modern
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0.17763
VersionInfoVersion={#AppVersion}
VersionInfoProductName={#AppName}
VersionInfoDescription={#AppName} installer
CloseApplications=no
LicenseFile=..\LICENSE

[Languages]
Name: "english"; MessagesFile: "compiler:Default.isl"

[Tasks]
Name: "startup"; Description: "Start Saerch when I sign in to Windows"; GroupDescription: "Options:"
Name: "desktopicon"; Description: "Create a desktop shortcut"; GroupDescription: "Options:"; Flags: unchecked
Name: "everything"; Description: "Install Everything (voidtools) for instant search of every file on this PC (downloads it with winget)"; GroupDescription: "Optional:"; Check: NeedsEverything

[Files]
Source: "..\build\{#AppExe}"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\LICENSE"; DestDir: "{app}"; DestName: "LICENSE.txt"; Flags: ignoreversion
Source: "..\README.md"; DestDir: "{app}"; Flags: ignoreversion

[Icons]
Name: "{autoprograms}\{#AppName}"; Filename: "{app}\{#AppExe}"; AppUserModelID: "AmithJohn.Saerch"; Comment: "Search apps, files and the web"
Name: "{autoprograms}\{#AppName} Settings"; Filename: "{app}\{#AppExe}"; Parameters: "--settings"; IconFilename: "{app}\{#AppExe}"
Name: "{autodesktop}\{#AppName}"; Filename: "{app}\{#AppExe}"; Tasks: desktopicon

[Registry]
Root: HKCU; Subkey: "Software\Microsoft\Windows\CurrentVersion\Run"; ValueType: string; ValueName: "Saerch"; ValueData: """{app}\{#AppExe}"" --background"; Tasks: startup

[Run]
Filename: "{code:WingetPath}"; Parameters: "install -e --id voidtools.Everything --accept-package-agreements --accept-source-agreements --disable-interactivity"; StatusMsg: "Installing Everything…"; Flags: runhidden waituntilterminated; Tasks: everything
Filename: "{app}\{#AppExe}"; Description: "Start Saerch now (then press Alt+Space)"; Flags: postinstall nowait skipifsilent
Filename: "{app}\{#AppExe}"; Parameters: "--background"; Flags: nowait skipifnotsilent

[Code]
function WingetPath(Param: String): String;
begin
  Result := ExpandConstant('{localappdata}\Microsoft\WindowsApps\winget.exe');
end;

function NeedsEverything: Boolean;
begin
  Result := not FileExists(ExpandConstant('{commonpf64}\Everything\Everything.exe'))
        and not FileExists(ExpandConstant('{commonpf32}\Everything\Everything.exe'))
        and not FileExists(ExpandConstant('{localappdata}\Programs\Everything\Everything.exe'))
        and FileExists(WingetPath(''));
end;

// Close a running Saerch: ask it to quit (it saves what it learned), then make sure it's gone.
// Nothing here waits on Saerch itself, so a stuck copy can never stall Setup.
procedure CloseSaerch(Exe: String);
var
  Code: Integer;
begin
  if FileExists(Exe) then
    Exec(Exe, '--quit', '', SW_HIDE, ewNoWait, Code);
  Sleep(1000);
  Exec(ExpandConstant('{sys}\taskkill.exe'), '/F /IM {#AppExe}', '', SW_HIDE, ewWaitUntilTerminated, Code);
end;

function PrepareToInstall(var NeedsRestart: Boolean): String;
begin
  CloseSaerch(ExpandConstant('{app}\{#AppExe}'));
  Result := '';
end;

// Saerch's own "Start with Windows" switch writes the same Run value; remove it either way.
procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
begin
  if CurUninstallStep = usUninstall then
    CloseSaerch(ExpandConstant('{app}\{#AppExe}'));
  if CurUninstallStep = usPostUninstall then
    RegDeleteValue(HKEY_CURRENT_USER, 'Software\Microsoft\Windows\CurrentVersion\Run', 'Saerch');
end;
