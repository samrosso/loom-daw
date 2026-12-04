; Loom installer (Inno Setup 6.3+). Built by scripts/package.ps1, which
; passes SourceExe, AppVersion and IconFile on the ISCC command line.
;
; Loom.exe is self-contained: static MSVC runtime, statically linked
; WebView2 loader, UI compiled in. The only outside dependency is the
; Microsoft Edge WebView2 Runtime, which Windows 11 ships and some
; Windows 10 PCs lack. This installer fetches it when missing; Loom.exe
; also checks at launch (Source/App/WebView2Runtime.cpp), so the portable
; exe is covered too.

#ifndef SourceExe
  #error SourceExe is not defined. Build through scripts\package.ps1.
#endif
#ifndef AppVersion
  #define AppVersion "0.0.0"
#endif
#ifndef NoticesFile
  #error NoticesFile is not defined. Build through scripts\package.ps1.
#endif
; Same repository as CMakeLists.txt's LOOM_SOURCE_URL. A fork passes its own
; with /DAppURL=... on the ISCC command line.
#ifndef AppURL
  #define AppURL "https://github.com/samrosso/loom-daw"
#endif

[Setup]
AppId={{4B2CA500-5783-4D7D-A403-A9F73F40E460}
AppName=Loom
AppVersion={#AppVersion}
AppVerName=Loom {#AppVersion}
AppPublisher=Samuel Rosso
AppCopyright=Copyright (C) 2026 Samuel Rosso. AGPL-3.0-or-later.
AppPublisherURL={#AppURL}
AppSupportURL={#AppURL}/issues
AppUpdatesURL={#AppURL}/releases
; Setup.exe's own version resource. Without it the file version is blank.
VersionInfoVersion={#AppVersion}
VersionInfoProductName=Loom
DefaultDirName={autopf}\Loom
DefaultGroupName=Loom
DisableProgramGroupPage=yes
; Per-user install by default, no admin needed. The dialog lets an admin
; install for all users instead.
PrivilegesRequired=lowest
PrivilegesRequiredOverridesAllowed=dialog
; x64 build. x64compatible also admits Windows 11 on ARM, which runs x64
; binaries under emulation.
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
; WebView2 needs Windows 10 or later.
MinVersion=10.0
OutputDir=..\build\installer
OutputBaseFilename=Loom-{#AppVersion}-Setup
#ifdef IconFile
SetupIconFile={#IconFile}
#endif
UninstallDisplayIcon={app}\Loom.exe
UninstallDisplayName=Loom
Compression=lzma2/max
SolidCompression=yes
WizardStyle=modern
; Loom is single-instance; make the user close it before overwriting.
CloseApplications=yes
RestartApplications=no

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"; Flags: unchecked

[Files]
Source: "{#SourceExe}"; DestDir: "{app}"; Flags: ignoreversion
; AGPLv3 text plus every bundled component's licence. MIT/BSD/zlib/OFL
; notices must travel with the binary.
Source: "..\LICENSE"; DestDir: "{app}"; DestName: "LICENSE.txt"; Flags: ignoreversion
Source: "{#NoticesFile}"; DestDir: "{app}"; Flags: ignoreversion

[Icons]
Name: "{autoprograms}\Loom"; Filename: "{app}\Loom.exe"
Name: "{autodesktop}\Loom"; Filename: "{app}\Loom.exe"; Tasks: desktopicon

[Run]
Filename: "{app}\Loom.exe"; Description: "{cm:LaunchProgram,Loom}"; Flags: nowait postinstall skipifsilent

[Code]
const
  WebView2ClientKey = 'Software\Microsoft\EdgeUpdate\Clients\{F3017226-FE2A-4295-8BDF-00C3A9A7E4C5}';
  WebView2BootstrapperUrl = 'https://go.microsoft.com/fwlink/p/?LinkId=2124703';

var
  DownloadPage: TDownloadWizardPage;

{ Microsoft's documented detection: a per-machine install registers under
  the 32-bit HKLM view, a per-user one under HKCU. A missing, empty or
  0.0.0.0 "pv" value means not installed. }
function HasWebView2Version(RootKey: Integer): Boolean;
var
  Version: String;
begin
  Result := RegQueryStringValue(RootKey, WebView2ClientKey, 'pv', Version)
            and (Version <> '') and (Version <> '0.0.0.0');
end;

function WebView2Installed: Boolean;
begin
  Result := HasWebView2Version(HKLM32) or HasWebView2Version(HKCU);
end;

function OnDownloadProgress(const Url, FileName: String; const Progress, ProgressMax: Int64): Boolean;
begin
  Result := True;
end;

procedure InitializeWizard;
begin
  DownloadPage := CreateDownloadPage(SetupMessage(msgWizardPreparing), SetupMessage(msgPreparingDesc), @OnDownloadProgress);
end;

procedure InstallWebView2;
var
  ResultCode: Integer;
begin
  DownloadPage.Clear;
  DownloadPage.Add(WebView2BootstrapperUrl, 'MicrosoftEdgeWebview2Setup.exe', '');
  DownloadPage.Show;
  try
    try
      DownloadPage.Download;
      { ShellExec, not Exec: the bootstrapper may need to raise a UAC prompt. }
      if not ShellExec('', ExpandConstant('{tmp}\MicrosoftEdgeWebview2Setup.exe'), '/silent /install',
                       '', SW_HIDE, ewWaitUntilTerminated, ResultCode) then
        Log('WebView2 bootstrapper did not start: ' + SysErrorMessage(ResultCode))
      else
        Log('WebView2 bootstrapper exit code ' + IntToStr(ResultCode));
    except
      if not DownloadPage.AbortedByUser then
        Log('WebView2 download failed: ' + GetExceptionMessage);
    end;
  finally
    DownloadPage.Hide;
  end;

  if not WebView2Installed then
    MsgBox('The Microsoft Edge WebView2 Runtime could not be installed right now.' + #13#10#13#10 +
           'Loom will offer to install it again the first time it starts.',
           mbInformation, MB_OK);
end;

function NextButtonClick(CurPageID: Integer): Boolean;
begin
  Result := True;
  if (CurPageID = wpReady) and not WebView2Installed then
    InstallWebView2;
end;

{ Loom registers .loomproj under HKCU itself (Source/App/FileAssociation.cpp).
  Remove it on uninstall, but only if it still points at Loom. }
procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
var
  ProgId: String;
begin
  if CurUninstallStep = usPostUninstall then
  begin
    if RegQueryStringValue(HKCU, 'Software\Classes\.loomproj', '', ProgId) and (ProgId = 'Loom.Project') then
      RegDeleteKeyIncludingSubkeys(HKCU, 'Software\Classes\.loomproj');
    RegDeleteKeyIncludingSubkeys(HKCU, 'Software\Classes\Loom.Project');
  end;
end;
