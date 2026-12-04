; Klytotech's Windows installer (Inno Setup 6): a per-user install with no
; administrator rights, a Start menu entry, .kproj files opened by the
; editor, and an uninstaller. tools/dist/make-installer.sh runs it:
;
;   ISCC.exe /DTree=<install tree> /DVersion=1.0.0 /DOutDir=<dir> klytotech.iss
;
; With /DSign the installer and the uninstaller are signed through the
; sign tool named "kly" (ISCC /Skly=...; see make-installer.sh and the
; release workflow).

#ifndef Tree
  #error Pass /DTree=<the zig build dist tree for x86_64-windows>
#endif
#ifndef Version
  #error Pass /DVersion=<version>
#endif
#ifndef OutDir
  #define OutDir "."
#endif

[Setup]
AppId={{6B1E3A52-0C5D-4E8B-9A57-4B6C2D1F7E31}
AppName=Klytotech
AppVersion={#Version}
AppVerName=Klytotech {#Version}
AppPublisher=Klytotech
AppPublisherURL=https://klytotech.dev
AppSupportURL=https://github.com/aideendewinter/klytotech/issues
AppUpdatesURL=https://klytotech.dev/download
VersionInfoVersion={#Version}.0
VersionInfoProductName=Klytotech
VersionInfoDescription=Klytotech {#Version} installer
; Per user: %LOCALAPPDATA%\Programs\Klytotech, no UAC prompt. The dialog
; lets someone who wants it install for all users instead (as admin).
PrivilegesRequired=lowest
PrivilegesRequiredOverridesAllowed=dialog
DefaultDirName={autopf}\Klytotech
DefaultGroupName=Klytotech
DisableProgramGroupPage=yes
#if VER >= EncodeVer(6,3,0)
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
#else
ArchitecturesAllowed=x64
ArchitecturesInstallIn64BitMode=x64
#endif
MinVersion=10.0
LicenseFile={#Tree}\LICENSE
SetupIconFile=..\icons\klytotech.ico
UninstallDisplayIcon={app}\bin\klyto-editor.exe
UninstallDisplayName=Klytotech {#Version}
ChangesAssociations=yes
Compression=lzma2/max
SolidCompression=yes
WizardStyle=modern
OutputDir={#OutDir}
OutputBaseFilename=Klytotech-{#Version}-windows-x64-setup
#ifdef Sign
SignTool=kly
SignedUninstaller=yes
#endif

[Languages]
Name: "english"; MessagesFile: "compiler:Default.isl"

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"; Flags: unchecked
Name: "kproj"; Description: "Open Klytotech projects (.kproj) with the editor"; GroupDescription: "File types:"

[InstallDelete]
; An upgrade replaces the bundled toolchain, example and packs whole.
Type: filesandordirs; Name: "{app}\toolchain"
Type: filesandordirs; Name: "{app}\examples"
Type: filesandordirs; Name: "{app}\share\klytotech\packs"

[Files]
Source: "{#Tree}\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs

[Icons]
Name: "{autoprograms}\Klytotech Editor"; Filename: "{app}\bin\klyto-editor.exe"; WorkingDir: "{userdocs}"; Comment: "Make worlds of zones and portals, and build games from them"
Name: "{autodesktop}\Klytotech Editor"; Filename: "{app}\bin\klyto-editor.exe"; WorkingDir: "{userdocs}"; Tasks: desktopicon

[Registry]
; HKA: the current user's classes for a per-user install, the machine's
; for an all-users one.
Root: HKA; Subkey: "Software\Classes\.kproj"; ValueType: string; ValueName: ""; ValueData: "Klytotech.Project"; Flags: uninsdeletevalue; Tasks: kproj
Root: HKA; Subkey: "Software\Classes\Klytotech.Project"; ValueType: string; ValueName: ""; ValueData: "Klytotech project"; Flags: uninsdeletekey; Tasks: kproj
Root: HKA; Subkey: "Software\Classes\Klytotech.Project\DefaultIcon"; ValueType: string; ValueName: ""; ValueData: "{app}\bin\klyto-editor.exe,0"; Tasks: kproj
Root: HKA; Subkey: "Software\Classes\Klytotech.Project\shell\open\command"; ValueType: string; ValueName: ""; ValueData: """{app}\bin\klyto-editor.exe"" ""%1"""; Tasks: kproj
Root: HKA; Subkey: "Software\Classes\Applications\klyto-editor.exe\SupportedTypes"; ValueType: string; ValueName: ".kproj"; ValueData: ""; Flags: uninsdeletekey

[Run]
Filename: "{app}\bin\klyto-editor.exe"; Description: "{cm:LaunchProgram,Klytotech Editor}"; Flags: nowait postinstall skipifsilent
