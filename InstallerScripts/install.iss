[Setup]
; --- App Info ---
AppName=HumbleShot
AppVersion=1.0.0
AppPublisher=sultan papagani
AppCopyright=Copyright (C) 2026
; Default installation folder (usually C:\Program Files\HumbleShot)
DefaultDirName={autopf}\HumbleShot
DefaultGroupName=HumbleShot
; Icon for the Windows "Add/Remove Programs" list
UninstallDisplayIcon={app}\HumbleShot.exe

; --- Compression & Output ---
Compression=lzma2
SolidCompression=yes
; Where the setup.exe will be saved
OutputDir=userdocs:InnoSetupOutput
OutputBaseFilename=HumbleShot_Installer_v1.0
; App architecture
ArchitecturesInstallIn64BitMode=x64

[Files]
; IMPORTANT: Change the Source path below to wherever your Release .exe actually is!
Source: "C:\Users\sultan\source\repos\HumbleShot\x64\Release\HumbleShot.exe"; DestDir: "{app}"; Flags: ignoreversion

[Tasks]
; Desktop Icon (defaults to unchecked)
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"; Flags: unchecked
; Run on Startup (Defaults to CHECKED because we omitted the 'unchecked' flag)
Name: "startuponboot"; Description: "Start HumbleShot automatically when Windows starts"; GroupDescription: "Additional tasks:"

[Icons]
; Start Menu Shortcut
Name: "{group}\HumbleShot"; Filename: "{app}\HumbleShot.exe"
; Desktop Shortcut
Name: "{autodesktop}\HumbleShot"; Filename: "{app}\HumbleShot.exe"; Tasks: desktopicon

[Registry]
; Adds the app to the Windows Startup registry if the task above is checked
Root: HKCU; Subkey: "Software\Microsoft\Windows\CurrentVersion\Run"; ValueType: string; ValueName: "HumbleShot"; ValueData: """{app}\HumbleShot.exe"""; Tasks: startuponboot; Flags: uninsdeletevalue

; Clean up the user settings we stored in the registry (Hotkeys, Safe Area) if they uninstall
Root: HKCU; Subkey: "Software\HumbleShot"; Flags: uninsdeletekeyifempty

[Run]
; Launch the app automatically when the installer finishes
Filename: "{app}\HumbleShot.exe"; Description: "Launch HumbleShot now"; Flags: nowait postinstall skipifsilent