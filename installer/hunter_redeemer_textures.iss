; Standalone, extraction-only Setup for the hi-res texture pack (after Auto Modellista Recomp's, itself after Halo 2
; Recomp's halo2_textures.iss). Built by scripts\build_installer.ps1 once installer\build_texture_pack.py has written
; texture_payload.iss. It finds the game folder (beside this EXE, the one the game Setup installed to, or
; C:\Games\Hunter Redeemer, or the one the player picks), downloads the pack's .bin parts from the textures-<n> release
; (or uses the ones beside it), checks each against texture_payload.iss and extracts them into the game's
; textures\replacement folder.
#include "texture_payload.iss"
#ifndef AppVersion
#define AppVersion "1.0.0"
#endif
#ifndef OutSuffix
#define OutSuffix ""
#endif
#ifndef ImportDir
#define ImportDir "..\out\installer"
#endif
#define GameGuid "5C1E7B2A-9D43-4F6E-8A27-3B5D0C9E1F64"
#define GameExe "HunterRedeemer.exe"

[Setup]
AppId={{{#PackGuid}}
AppName=Hunter: The Reckoning - Redeemer Hi-Res Textures
AppVersion={#TextureVersion}
AppPublisher=dalves408/hunter-redeemer-recomp
AppPublisherURL=https://github.com/dalves408/hunter-redeemer-recomp
DefaultDirName={code:GameDir}
UsePreviousAppDir=no
AppendDefaultDirName=no
DisableDirPage=no
DisableProgramGroupPage=yes
DisableWelcomePage=no
DirExistsWarning=no
Uninstallable=no
CreateUninstallRegKey=no
PrivilegesRequired=lowest
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0
CloseApplications=yes
CloseApplicationsFilter={#GameExe},Config.exe
SetupIconFile=..\resources\hunter_redeemer.ico
WizardStyle=modern dark polar
WizardBackColor=#0e1834
WizardBackColorDynamicDark=#0e1834
WizardBackImageFile=art\wizard_back.png
WizardBackImageFileDynamicDark=art\wizard_back.png
WizardImageFile=art\wizard_large_100.png,art\wizard_large_125.png,art\wizard_large_150.png,art\wizard_large_200.png
WizardSmallImageFile=art\wizard_small_100.png,art\wizard_small_125.png,art\wizard_small_150.png,art\wizard_small_200.png
OutputDir=Output
OutputBaseFilename=HunterRedeemer-HiRes-Textures-{#TextureVersion}-Setup{#OutSuffix}
; the folder page's free-space line: the extracted pack plus the downloaded parts while it is extracted
ExtraDiskSpaceRequired={#TextureExtractedBytes + TextureDownloadBytes}
ArchiveExtraction=enhanced/nopassword
Compression=lzma2/max
SolidCompression=yes

[Messages]
WelcomeLabel1=Hunter: The Reckoning - Redeemer Hi-Res Textures
#ifdef TexturePatchFrom
WelcomeLabel2=Add the hi-res texture pack revision {#TextureVersion} ({#TextureFileCount} textures, upscaled 4x) to the Hunter: The Reckoning - Redeemer recomp.%n%nIf texture pack revision {#TexturePatchFrom} is already installed, Setup downloads only a small update (about {#TexturePatchBytes / 1000000 + 1} MB) and replaces the changed textures. Otherwise it uses the texture-*.bin files beside this EXE, or downloads the full pack ({#TexturePartCount} parts, about {#TextureDownloadBytes / 1000000} MB in all). An interrupted download resumes when you run Setup again.%n%nRequires the Hunter: The Reckoning - Redeemer recomp 1.0.0 or newer.
#else
WelcomeLabel2=Add the hi-res texture pack ({#TextureFileCount} textures, upscaled 4x) to the Hunter: The Reckoning - Redeemer recomp.%n%nSetup uses the texture-*.bin files beside this EXE if they are there; otherwise it downloads them ({#TexturePartCount} parts, about {#TextureDownloadBytes / 1000000} MB in all). An interrupted download resumes when you run Setup again.%n%nRequires the Hunter: The Reckoning - Redeemer recomp 1.0.0 or newer.
#endif
SelectDirLabel3=Choose your installed Hunter: The Reckoning - Redeemer folder (the one with HunterRedeemer.exe).
ButtonInstall=&Extract
ReadyLabel1=Ready to extract the hi-res texture pack.
ReadyLabel2a=Click Extract to continue, or Back to choose another game folder.
StatusExtractFiles=Extracting texture pack...
FinishedHeadingLabel=Texture pack installed
FinishedLabel=The hi-res textures are in the game's textures\replacement folder and load when the game starts. Hi-res textures in the F1 menu or Config.exe switches them off.

[Files]
Source: "{#ImportDir}\hunter_texture_download.exe"; Flags: dontcopy

[Code]
#include "texture_download_code.iss"
function GameExists(Dir: String): Boolean;
begin
  Result := FileExists(Dir + '\{#GameExe}');
end;

{ The folder this EXE was started from when it is the game folder, else the one the game Setup installed to, else the
  default install folder, else '' and the player picks it on the folder page. }
function FindGameDir: String;
var Dir: String;
begin
  Result := '';
  if GameExists(RemoveBackslashUnlessRoot(ExpandConstant('{src}'))) then
    Result := RemoveBackslashUnlessRoot(ExpandConstant('{src}'))
  else if RegQueryStringValue(HKCU, 'Software\Microsoft\Windows\CurrentVersion\Uninstall\{{#GameGuid}}_is1',
      'InstallLocation', Dir) and GameExists(RemoveBackslashUnlessRoot(Dir)) then
    Result := RemoveBackslashUnlessRoot(Dir)
  else if GameExists('C:\Games\Hunter Redeemer') then
    Result := 'C:\Games\Hunter Redeemer';
end;

function GameDir(Param: String): String;
begin
  Result := FindGameDir;
  if Result = '' then Result := 'C:\Games\Hunter Redeemer';
end;

function CheckGame(Dir: String): String;
begin
  Result := '';
  if not GameExists(Dir) then
    Result := 'Choose the installed Hunter: The Reckoning - Redeemer folder (the one with {#GameExe}).';
end;

function NextButtonClick(CurPageID: Integer): Boolean;
var Error: String;
begin
  Result := True;
  if (CurPageID = wpSelectDir) and not WizardSilent then begin
    Error := CheckGame(RemoveBackslashUnlessRoot(WizardDirValue));
    if Error <> '' then begin
      MsgBox(Error, mbError, MB_OK);
      Result := False;
    end;
  end;
end;

function PrepareToInstall(var NeedsRestart: Boolean): String;
begin
  { Silent installs must fail cleanly instead of waiting at a directory-page dialog. }
  Result := CheckGame(RemoveBackslashUnlessRoot(ExpandConstant('{app}')));
  if Result = '' then Result := PrepareTexturePayload(1048576);
end;

procedure CurPageChanged(CurPageID: Integer);
begin
  if CurPageID = wpReady then begin
    if TexturePackNeedsInstall then begin
      WizardForm.NextButton.Caption := SetupMessage(msgButtonInstall);
      WizardForm.PageNameLabel.Caption := SetupMessage(msgWizardReady);
      WizardForm.PageDescriptionLabel.Caption := SetupMessage(msgReadyLabel1);
      WizardForm.ReadyLabel.Caption := SetupMessage(msgReadyLabel2a);
    end else begin
      WizardForm.NextButton.Caption := '&Continue';
      WizardForm.PageNameLabel.Caption := 'Texture pack already installed';
      WizardForm.PageDescriptionLabel.Caption := 'This revision is already in this game folder.';
      WizardForm.ReadyLabel.Caption := 'Click Continue to finish. No download or extraction is needed.';
    end;
  end;
  if (CurPageID = wpFinished) and TexturePackAlreadyCurrent then begin
    WizardForm.FinishedHeadingLabel.Caption := 'Texture pack already installed';
    WizardForm.FinishedLabel.Caption := 'This hi-res texture pack is already installed. No download or extraction was needed.';
  end;
end;

function UpdateReadyMemo(Space, NewLine, MemoUserInfoInfo, MemoDirInfo, MemoTypeInfo, MemoComponentsInfo,
  MemoGroupInfo, MemoTasksInfo: String): String;
begin
  Result := MemoDirInfo;
  if not TexturePackNeedsInstall then
    Result := Result + NewLine + NewLine + 'This hi-res texture pack is already installed. No download or extraction is needed.'
  else
    Result := Result + NewLine + NewLine + TextureDownloadPlanText;
end;

procedure CancelButtonClick(CurPageID: Integer; var Cancel, Confirm: Boolean);
begin
  TextureCancelButtonClick(Cancel, Confirm);
end;

procedure CurStepChanged(CurStep: TSetupStep);
begin
  if CurStep = ssPostInstall then
    InstallTexturePack;
  if CurStep = ssDone then TextureFinishCacheChoice;
end;

procedure DeinitializeSetup;
begin
  TextureCleanupOnExit;
end;

function GetCustomSetupExitCode: Integer;
begin
  Result := 0;
  if not TexturePackInstalled then Result := 1;
end;
