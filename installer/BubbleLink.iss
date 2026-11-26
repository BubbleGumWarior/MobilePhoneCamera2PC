; BubbleLink Windows installer (Inno Setup 6). Built by ..\release.ps1, which passes:
;   /DAppVersion=x.y.z   /DAppDir=<published app folder>   /DVCamDll=<BubbleLinkVCam.dll>
;
; Installs the desktop app (self-contained, no .NET install needed) and the virtual camera DLL,
; registers the camera with Windows, allows BubbleLink through the firewall for the local network
; only (Private profile, LocalSubnet), and optionally starts it at sign-in.

#ifndef AppVersion
  #define AppVersion "0.0.0"
#endif
#ifndef AppDir
  #define AppDir "..\dist\app"
#endif
#ifndef VCamDll
  #define VCamDll "..\desktop\native\build\Release\BubbleLinkVCam.dll"
#endif

#define FirewallRule "BubbleLink (local network only)"

[Setup]
AppId={{469E38E8-347B-411D-9CA7-35FE04CD142E}
AppName=BubbleLink
AppVersion={#AppVersion}
AppVerName=BubbleLink {#AppVersion}
AppPublisher=BubbleLink
DefaultDirName={autopf}\BubbleLink
DisableProgramGroupPage=yes
DisableDirPage=auto
OutputDir=..\dist
OutputBaseFilename=BubbleLink-Setup-{#AppVersion}
SetupIconFile=..\assets\bubblelink.ico
UninstallDisplayIcon={app}\BubbleLink.exe
UninstallDisplayName=BubbleLink
Compression=lzma2/max
SolidCompression=yes
WizardStyle=modern
; The Windows virtual camera API needs Windows 11.
MinVersion=10.0.22000
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
; Registering the camera (HKLM) and the firewall rule need admin rights.
PrivilegesRequired=admin
CloseApplications=yes
RestartApplications=no

[Tasks]
Name: "autostart"; Description: "Start BubbleLink when I sign in (keeps the BubbleLink camera available)"; GroupDescription: "Options:"
Name: "desktopicon"; Description: "Create a desktop shortcut"; GroupDescription: "Options:"; Flags: unchecked

[Files]
Source: "{#AppDir}\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs
; Loaded by the Windows Frame Server service (stopped before copying, see PrepareToInstall); if a
; camera app still holds it, it's replaced after a restart. Deliberately no uninsrestartdelete: a
; queued delete would remove the DLL of a later reinstall at the next reboot.
Source: "{#VCamDll}"; DestDir: "{app}"; Flags: ignoreversion regserver restartreplace
Source: "clear-pending-delete.ps1"; Flags: dontcopy

[Icons]
Name: "{autoprograms}\BubbleLink"; Filename: "{app}\BubbleLink.exe"
Name: "{autodesktop}\BubbleLink"; Filename: "{app}\BubbleLink.exe"; Tasks: desktopicon

[Registry]
; Per-user autostart for the user running setup.
Root: HKCU; Subkey: "Software\Microsoft\Windows\CurrentVersion\Run"; ValueType: string; ValueName: "BubbleLink"; \
  ValueData: """{app}\BubbleLink.exe"" --minimized"; Tasks: autostart; Flags: uninsdeletevalue

[Run]
Filename: "{sys}\netsh.exe"; Parameters: "advfirewall firewall delete rule name=""{#FirewallRule}"""; Flags: runhidden
Filename: "{sys}\netsh.exe"; \
  Parameters: "advfirewall firewall add rule name=""{#FirewallRule}"" dir=in action=allow program=""{app}\BubbleLink.exe"" protocol=TCP localport=47800 remoteip=LocalSubnet profile=private enable=yes"; \
  Flags: runhidden; StatusMsg: "Allowing BubbleLink on your local network..."
Filename: "{app}\BubbleLink.exe"; Description: "Start BubbleLink now"; Flags: nowait postinstall skipifsilent runasoriginaluser

[UninstallRun]
Filename: "{sys}\taskkill.exe"; Parameters: "/IM BubbleLink.exe /F"; Flags: runhidden; RunOnceId: "StopApp"
; Let Windows' camera service release the camera DLL so it can be deleted now.
Filename: "{sys}\net.exe"; Parameters: "stop FrameServer /y"; Flags: runhidden; RunOnceId: "StopFrameServer"
Filename: "{sys}\netsh.exe"; Parameters: "advfirewall firewall delete rule name=""{#FirewallRule}"""; Flags: runhidden; RunOnceId: "RemoveFirewallRule"

[Code]
// Prepares the camera DLL location for (re)installing:
//  * stops Windows' camera service (it restarts on demand), which may still hold an older DLL,
//    so setup can replace the file now instead of after a reboot;
//  * cancels a delete-at-restart an older uninstaller may have queued for the DLL, which would
//    otherwise delete the new DLL on the next reboot.
procedure ReleaseCameraDll(const DllPath: String);
var
  ResultCode: Integer;
begin
  Exec(ExpandConstant('{sys}\net.exe'), 'stop FrameServer /y', '', SW_HIDE, ewWaitUntilTerminated, ResultCode);
  ExtractTemporaryFile('clear-pending-delete.ps1');
  Exec(ExpandConstant('{sys}\WindowsPowerShell\v1.0\powershell.exe'),
    '-NoProfile -ExecutionPolicy Bypass -File "' + ExpandConstant('{tmp}\clear-pending-delete.ps1') +
    '" -Path "' + DllPath + '"', '', SW_HIDE, ewWaitUntilTerminated, ResultCode);
end;

// Must run before Setup's own "pending rename/delete" check, so do the default location up front.
function InitializeSetup(): Boolean;
begin
  ReleaseCameraDll(ExpandConstant('{autopf}\BubbleLink\BubbleLinkVCam.dll'));
  Result := True;
end;

// And the chosen location, in case it isn't the default.
function PrepareToInstall(var NeedsRestart: Boolean): String;
begin
  if CompareText(ExpandConstant('{app}'), ExpandConstant('{autopf}\BubbleLink')) <> 0 then
    ReleaseCameraDll(ExpandConstant('{app}\BubbleLinkVCam.dll'));
  Result := '';
end;

[Messages]
FinishedLabel=BubbleLink is installed.%n%nOpen it, then on your phone tap Pair and scan the code shown. The camera appears in apps as "BubbleLink (Windows Virtual Camera)".
