; Inno Setup script for the Hunter: The Reckoning - Redeemer recompilation (Windows 10/11, 64-bit).
; Modelled on RedCard 2003's redcard_2003.iss. Build the game first (scripts\build_installer.ps1),
; then:
;   "%LOCALAPPDATA%\Programs\Inno Setup 6\ISCC.exe" /DAppVersion=... /DBuildDir=... /DImportDir=... installer\hunter_redeemer.iss
; Output: installer\Output\HunterRedeemer-Setup-<version>.exe
; Installs one executable. The game's own files are not included: Setup copies them from the player's disc image or
; folder into {app}\assets with the game's own --prepare (src/common/prepare.cpp), as Recomp Launcher does, which checks default.xbe and every file. If the game is already
; installed (its files are in place), Setup only updates the program files and does not ask for the disc.
#ifndef AppVersion
#define AppVersion "1.0.0"
#endif
#ifndef OutSuffix
#define OutSuffix ""
#endif
#ifndef GameGuid
#define GameGuid "5C1E7B2A-9D43-4F6E-8A27-3B5D0C9E1F64"
#endif
#ifndef BuildDir
#define BuildDir "..\out\build\release"
#endif
#ifndef ImportDir
#define ImportDir "..\out\installer"
#endif
#define AppName "Hunter: The Reckoning - Redeemer"
#define ShortcutName "Hunter - The Reckoning - Redeemer"
#define GameExe "HunterRedeemer.exe"
#define ConfigExe "Config.exe"
#define IconFile "Hunter Redeemer.ico"
; The hi-res texture pack (build_texture_pack.py writes texture_payload.iss): an optional task that downloads its .bin
; parts from the textures-<n> release, or uses the ones beside Setup, and extracts them into textures\replacement.
; As in Auto Modellista Recomp's installer.
#if FileExists(AddBackslash(SourcePath) + "texture_payload.iss")
#define HasTextures
#include "texture_payload.iss"
#endif

[Setup]
AppId={{{#GameGuid}}
AppName={#AppName}
AppVersion={#AppVersion}
AppPublisher=dalves408/hunter-redeemer-recomp
AppPublisherURL=https://github.com/dalves408/hunter-redeemer-recomp
AppSupportURL=https://github.com/dalves408/hunter-redeemer-recomp/issues
VersionInfoVersion={#AppVersion}
DefaultDirName=C:\Games\Hunter Redeemer
DefaultGroupName={#ShortcutName}
DisableProgramGroupPage=yes
; the folder page is always shown; an existing install is found by AppId and pre-filled
DisableDirPage=no
UsePreviousAppDir=yes
; a running game is closed so its exe can be replaced
CloseApplications=yes
CloseApplicationsFilter={#GameExe},{#ConfigExe}
PrivilegesRequired=lowest
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0
SetupIconFile=..\resources\hunter_redeemer.ico
UninstallDisplayIcon={app}\{#IconFile}
; Windows keeps icons by path, and an earlier test install's placeholder stayed on the shortcuts: they use an icon file
; no earlier version installed, and Setup asks Explorer to refresh its icons when it finishes
ChangesAssociations=yes
OutputDir=Output
OutputBaseFilename=HunterRedeemer-Setup-{#AppVersion}{#OutSuffix}
Compression=lzma2
SolidCompression=yes
; the look of the game's menus (art\make_ui.py): dark, the night blue of the cover, Kaylie and the logo at the side
WizardStyle=modern dark polar
WizardBackColor=#0e1834
WizardBackColorDynamicDark=#0e1834
WizardBackImageFile=art\wizard_back.png
WizardBackImageFileDynamicDark=art\wizard_back.png
WizardImageFile=art\wizard_large_100.png,art\wizard_large_125.png,art\wizard_large_150.png,art\wizard_large_200.png
WizardSmallImageFile=art\wizard_small_100.png,art\wizard_small_125.png,art\wizard_small_150.png,art\wizard_small_200.png

[Messages]
WelcomeLabel2=This installs the PC recompilation of Hunter: The Reckoning - Redeemer.%n%nThe game's own files are not included. You need your own copy of the Xbox disc (USA): a disc image (.iso or .xiso) or a folder with the game's files. Setup will ask for it and copy the files it needs.

[Files]
Source: "{#BuildDir}\{#GameExe}"; DestDir: "{app}"; Flags: ignoreversion
; Microsoft's HLSL compiler under a name of the game's own (sdk/runtime/gpu/hlsl.h): Proton's d3dcompiler_47 cannot
; build the game's shaders (a black screen with sound)
Source: "{#BuildDir}\hr_d3dcompiler_47.dll"; DestDir: "{app}"; Flags: ignoreversion
; the settings outside the game, the same as its F1 menu
Source: "{#BuildDir}\{#ConfigExe}"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\resources\hunter_redeemer.ico"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\sdk\THIRD_PARTY.txt"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\resources\hunter_redeemer.ico"; DestDir: "{app}"; DestName: "{#IconFile}"; Flags: ignoreversion
; the shader keys: the game builds their shaders at its first start, behind a "PREPARING SHADERS" panel, so no scene
; stalls compiling them later (scripts/merge_shader_keys.py grows the list from players' logs)
#if FileExists(AddBackslash(SourcePath) + "shader_keys.bin")
Source: "shader_keys.bin"; DestDir: "{app}"; Flags: ignoreversion
#endif
; RecompLauncher reads this (its Developer tools can also add an installed copy as a build)
Source: "{#BuildDir}\recomplauncher.json"; DestDir: "{app}"; Flags: ignoreversion
#ifdef HasTextures
; the hi-res texture pack's download helper, run from Setup's temp folder when the texture task is chosen
Source: "{#ImportDir}\hunter_texture_download.exe"; Flags: dontcopy
#endif

[Icons]
Name: "{autoprograms}\{#ShortcutName}"; Filename: "{app}\{#GameExe}"; WorkingDir: "{app}"; IconFilename: "{app}\{#IconFile}"
Name: "{autoprograms}\{#ShortcutName} - Settings"; Filename: "{app}\{#ConfigExe}"; WorkingDir: "{app}"; IconFilename: "{app}\{#IconFile}"
Name: "{autodesktop}\{#ShortcutName}"; Filename: "{app}\{#GameExe}"; WorkingDir: "{app}"; IconFilename: "{app}\{#IconFile}"; Tasks: desktopicon

[Tasks]
Name: "desktopicon"; Description: "Create a desktop shortcut"; Flags: unchecked
#ifdef HasTextures
#ifdef TexturePatchFrom
Name: "hires"; Description: "Install the hi-res texture pack (4x textures, about {#TextureDownloadBytes / 1000000} MB download; only a small update if an earlier pack is installed)"; Flags: unchecked; Check: TexturePackNeedsInstall
#else
Name: "hiresupdate"; Description: "Update your hi-res texture pack to revision {#TextureVersion} (about {#TextureDownloadBytes / 1000000} MB download). Untick this to play with the original textures: the older pack is removed either way"; Check: TextureOlderPackInstalled
Name: "hires"; Description: "Install the hi-res texture pack revision {#TextureVersion} (4x textures, about {#TextureDownloadBytes / 1000000} MB download)"; Flags: unchecked; Check: TextureNewPackOffer
#endif
#endif

[Run]
Filename: "{app}\{#GameExe}"; Description: "Play Hunter: The Reckoning - Redeemer"; WorkingDir: "{app}"; Flags: postinstall nowait skipifsilent unchecked
Filename: "{app}\{#ConfigExe}"; Description: "Change the settings first (Config.exe)"; WorkingDir: "{app}"; Flags: postinstall nowait skipifsilent unchecked

[UninstallDelete]
; the game files Setup copied, and what the game writes beside itself while it runs; saves (hdd) are kept
Type: filesandordirs; Name: "{app}\assets"
Type: filesandordirs; Name: "{app}\logs"
Type: filesandordirs; Name: "{app}\CrashDumps"
Type: files; Name: "{app}\shaders.cache"
Type: files; Name: "{app}\shader_keys_local.bin"
Type: files; Name: "{app}\shader_keys_online.bin"
Type: files; Name: "{app}\shader_keys_shared.txt"
; the hi-res texture pack, the texture keys the game logged and Setup's downloaded texture archives
Type: filesandordirs; Name: "{app}\textures"
Type: filesandordirs; Name: "{app}\downloads"

[Code]
var
  SrcPage: TWizardPage;
  SrcEdit: TNewEdit;
  UpdateOnly, TasksShown: Boolean;
  CostumePacks: Integer;

#ifdef HasTextures
#define TextureOptional
#include "texture_download_code.iss"
#else
function WantTexturePack: Boolean; begin Result := False; end;
function TexturePackInstalled: Boolean; begin Result := False; end;
#endif

{ The game files are in place: default.xbe and some of the largest files, so an install that stopped halfway is not
  taken for a finished one. }
function GameFilesPresent(Dir: String): Boolean;
begin
  Result := FileExists(Dir + '\assets\default.xbe') and
            FileExists(Dir + '\assets\Media\menu.jam') and
            FileExists(Dir + '\assets\Media\playerjam.jam') and
            FileExists(Dir + '\assets\Media\Videos\ReedIntro.bik');
end;

procedure BrowseFile(Sender: TObject);
var
  F: String;
begin
  F := SrcEdit.Text;
  if GetOpenFileName('Select the disc image', F, '', 'Xbox disc images (*.iso;*.xiso)|*.iso;*.xiso|All files (*.*)|*.*', 'iso') then
    SrcEdit.Text := F;
end;

procedure BrowseFolder(Sender: TObject);
var
  D: String;
begin
  D := SrcEdit.Text;
  if BrowseForFolder('Select the folder that holds the game''s files (the one with default.xbe)', D, False) then
    SrcEdit.Text := D;
end;

procedure InitializeWizard;
var
  L: TNewStaticText;
  B1, B2: TNewButton;
begin
  SrcPage := CreateCustomPage(wpSelectDir, 'Your copy of the game',
    'Select the disc image or folder that Setup should copy the game files from.');
  L := TNewStaticText.Create(SrcPage);
  L.Parent := SrcPage.Surface;
  L.Caption := 'Disc image (.iso, .xiso) or a folder containing default.xbe:';
  L.Left := 0; L.Top := 0;
  SrcEdit := TNewEdit.Create(SrcPage);
  SrcEdit.Parent := SrcPage.Surface;
  SrcEdit.Left := 0; SrcEdit.Top := L.Height + 8;
  SrcEdit.Width := SrcPage.SurfaceWidth;
  SrcEdit.Text := ExpandConstant('{param:SOURCE|}');   { setup /SOURCE=<image or folder> for silent installs }
  B1 := TNewButton.Create(SrcPage);
  B1.Parent := SrcPage.Surface;
  B1.Caption := 'Disc image...';
  B1.Left := 0; B1.Top := SrcEdit.Top + SrcEdit.Height + 8;
  B1.Width := ScaleX(110);
  B1.OnClick := @BrowseFile;
  B2 := TNewButton.Create(SrcPage);
  B2.Parent := SrcPage.Surface;
  B2.Caption := 'Folder...';
  B2.Left := B1.Left + B1.Width + 8; B2.Top := B1.Top;
  B2.Width := ScaleX(110);
  B2.OnClick := @BrowseFolder;
end;

{ No disc is needed when the game files are already in the chosen folder. }
function ShouldSkipPage(PageID: Integer): Boolean;
begin
  Result := (PageID = SrcPage.ID) and GameFilesPresent(WizardDirValue);
end;

function NextButtonClick(CurPageID: Integer): Boolean;
begin
  Result := True;
  if CurPageID = SrcPage.ID then
    if (Trim(SrcEdit.Text) = '') or
       not (FileExists(Trim(SrcEdit.Text)) or DirExists(Trim(SrcEdit.Text))) then
    begin
      SuppressibleMsgBox('Select an existing disc image or folder.', mbError, MB_OK, IDOK);
      Result := False;
    end;
end;

function PrepareToInstall(var NeedsRestart: Boolean): String;
begin
  Result := '';
  if not GameFilesPresent(WizardDirValue) and
     ((Trim(SrcEdit.Text) = '') or not (FileExists(Trim(SrcEdit.Text)) or DirExists(Trim(SrcEdit.Text)))) then
    Result := 'Select your Hunter: The Reckoning - Redeemer Xbox disc image or extracted folder.';
#ifdef HasTextures
  { The texture parts are downloaded and checked before anything is installed; new game files need room too. }
  if Result = '' then
    if GameFilesPresent(WizardDirValue) then
      Result := PrepareTexturePayload(104857600)
    else
      Result := PrepareTexturePayload(2100000000);
#endif
end;

#ifdef HasTextures
procedure CancelButtonClick(CurPageID: Integer; var Cancel, Confirm: Boolean);
begin
  TextureCancelButtonClick(Cancel, Confirm);
end;

procedure DeinitializeSetup;
begin
  TextureCleanupOnExit;
end;

{ The "Ready to install" page says how the texture pack will be fetched. }
function UpdateReadyMemo(Space, NewLine, MemoUserInfoInfo, MemoDirInfo, MemoTypeInfo, MemoComponentsInfo,
  MemoGroupInfo, MemoTasksInfo: String): String;
begin
  Result := MemoDirInfo;
  if MemoTasksInfo <> '' then Result := Result + NewLine + NewLine + MemoTasksInfo;
  if WantTexturePack and TexturePackNeedsInstall then
    Result := Result + NewLine + NewLine + 'Hi-res texture pack: ' + TextureDownloadPlanText;
end;
#endif

procedure CurPageChanged(CurPageID: Integer);
begin
#ifdef HasTextures
  { The pack's parts are beside Setup (nothing to download) and the game folder has no current pack: the texture task
    starts ticked. It stays unticked when the pack would be downloaded. }
  if (CurPageID = wpSelectTasks) and not TasksShown then
  begin
    TasksShown := True;
    if TexturePackNeedsInstall and TextureAllPartsLocal then
      WizardSelectTasks('hires');
  end;
#endif
  if (CurPageID = wpFinished) and (CostumePacks > 0) then
    WizardForm.FinishedLabel.Caption := WizardForm.FinishedLabel.Caption + #13#10#13#10 +
      'Costume packs installed: ' + IntToStr(CostumePacks) + '. Press Up or Down on a hunter at character select.';
  if (CurPageID = wpFinished) and WantTexturePack and TexturePackInstalled then
    WizardForm.FinishedLabel.Caption := WizardForm.FinishedLabel.Caption + #13#10#13#10 +
      'The hi-res texture pack is installed (textures\replacement) and loads when the game starts. ' +
      'Hi-res textures in the F1 menu or Config.exe switches it off.';
end;

procedure CurStepChanged(CurStep: TSetupStep);
var
  Code: Integer;
  Msg: String;
begin
  if CurStep = ssInstall then
    UpdateOnly := GameFilesPresent(ExpandConstant('{app}'));
  { Costume packs put anywhere under hdd, or in a TDATA folder beside the game, go where the game looks for them. The
    game does the same at each start; its exit code is how many packs are in place. }
  if CurStep = ssPostInstall then
    if Exec(ExpandConstant('{app}\{#GameExe}'), '--prepare --dlc', ExpandConstant('{app}'), SW_HIDE,
        ewWaitUntilTerminated, Code) and (Code > 0) and (Code < 1000) then
    begin
      CostumePacks := Code;
      Log('Costume packs in place: ' + IntToStr(Code));
    end;
  if (CurStep = ssPostInstall) and not UpdateOnly then
  begin
    WizardForm.StatusLabel.Caption := 'Copying the game files from your disc (about 1.9 GB, a minute or two)...';
    WizardForm.FilenameLabel.Caption := '';
    if not Exec(ExpandConstant('{app}\{#GameExe}'),
        '--prepare ' + AddQuotes('--game=' + Trim(SrcEdit.Text)) + ' ' + AddQuotes('--out=' + ExpandConstant('{app}\assets')),
        ExpandConstant('{app}'), SW_HIDE, ewWaitUntilTerminated, Code) then
      Code := 99;
    if Code <> 0 then
    begin
      case Code of
        2: Msg := 'The disc image or folder could not be found.';
        3: Msg := 'That file is not an Xbox disc image.';
        4: Msg := 'That is not the supported version of Hunter: The Reckoning - Redeemer (the Xbox USA release).';
        5: Msg := 'Some game files are missing or damaged. The dump may be incomplete.';
        6: Msg := 'The game files could not be written to the install folder.';
      else
        Msg := 'The game files could not be copied.';
      end;
      SuppressibleMsgBox(Msg + #13#10#13#10 + 'The game was installed but cannot start yet. ' +
        'Run Setup again and select a correct disc image or folder.', mbError, MB_OK, IDOK);
    end;
  end;
#ifdef HasTextures
  { An earlier official texture pack is not kept: with the update unticked it is removed here; with it ticked the new
    revision replaces it (texture_download_code.iss). }
  if (CurStep = ssPostInstall) and TextureOlderPackInstalled and not WantTexturePack then
  begin
    if DelTree(ExpandConstant('{app}\textures\replacement'), True, True, True) then
      Log('The earlier official texture pack was removed (the update was not chosen).')
    else
      Log('The earlier official texture pack could not be removed completely.');
  end;
  if (CurStep = ssPostInstall) and GameFilesPresent(ExpandConstant('{app}')) then
  begin
    try
      InstallTexturePack;
    except
      SuppressibleMsgBox(GetExceptionMessage + #13#10#13#10 + 'The game is installed and plays with its own ' +
        'textures. Run Setup again to retry the texture pack.', mbError, MB_OK, IDOK);
    end;
  end;
  if CurStep = ssDone then TextureFinishCacheChoice;
#endif
end;

function GetCustomSetupExitCode: Integer;
begin
  Result := 0;
  if not GameFilesPresent(ExpandConstant('{app}')) or (WantTexturePack and not TexturePackInstalled) then
    Result := 1;
end;
