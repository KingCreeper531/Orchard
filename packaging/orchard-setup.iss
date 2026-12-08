; Orchard, built from WSM (github.com/mxhm11cr/WSM, Apache License 2.0). Same AppId as WSM, so it
; replaces (upgrades) an installed WSM or Orchard and keeps its macOS runtime, apps and settings.
; Their folder before the rename, %LOCALAPPDATA%\Programs\WSM, moves to ...\Programs\Orchard when
; someone runs setup, or when Orchard's own updater asks for it (/MOVE=1). An update another
; build's updater starts silently stays in place: that updater restarts bin\WsmManager.exe there.
; Build with ISCC /DStageDir="..." /DMyAppVersion="0.3.2" orchard-setup.iss
#ifndef MyAppVersion
  #define MyAppVersion "0.3.2"
#endif
; The numeric part (0.2.7-dev -> 0.2.7.0) for the file version fields, which take only digits.
#ifndef MyFileVersion
  #define MyFileVersion "0.3.2.0"
#endif
#ifndef AppIdValue
  #define AppIdValue "{{FC777B63-3C0A-4B29-9E05-817D50AA8BA9}"
#endif
#ifndef StageDir
  #define StageDir SourcePath + "..\dist\Orchard-" + MyAppVersion + "-win64"
#endif
; OldDefaultDir / NewDefaultDir: overridden only to test the move in a scratch folder.
#ifndef OldDefaultDir
  #define OldDefaultDir "{localappdata}\Programs\WSM"
#endif
#ifndef NewDefaultDir
  #define NewDefaultDir "{localappdata}\Programs\Orchard"
#endif
#ifndef OutputName
  #define OutputName "Orchard-Setup-" + MyAppVersion
#endif

[Setup]
AppId={#AppIdValue}
AppName=Orchard
AppVerName=Orchard {#MyAppVersion}
VersionInfoDescription=Orchard Setup
VersionInfoProductName=Orchard
AppVersion={#MyAppVersion}
VersionInfoVersion={#MyFileVersion}
AppPublisher=Orchard (based on WSM by mxhm11cr)
DefaultDirName={#NewDefaultDir}
DefaultGroupName=Orchard
UsePreviousAppDir=yes
DisableProgramGroupPage=yes
DisableReadyPage=no
PrivilegesRequired=lowest
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
OutputDir={#SourcePath}..\dist
OutputBaseFilename={#OutputName}
SetupIconFile={#SourcePath}..\assets\brand\orchard.ico
UninstallDisplayIcon={app}\bin\OrchardManager.exe
Compression=lzma2/fast
SolidCompression=yes
WizardStyle=modern
; Do not let Restart Manager shut down a VM or restart an old daemon mid-upgrade.
CloseApplications=no
RestartApplications=no
; Inno Setup 6.7 turns on Windows' RedirectionGuard for Setup and Uninstall, and the programs they
; start (Open Orchard, the restart after an update, orchard.exe uninstall-cleanup) inherit it. It
; refuses to follow junctions a non-elevated process made, and "Choose storage location" makes
; exactly those (runtime\reims-ctl\vms, installers, cache\tmp): an Orchard started by setup found
; its storage unreadable and offered to reset it. This setup runs as the user, writing only to the
; user's own folders, so the guard protects nothing here.
RedirectionGuard=no

[Files]
Source: "{#StageDir}\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs
; For the updater of a build from before the rename, which restarts bin\WsmManager.exe after
; installing; orchardd removes this copy once it isn't running.
Source: "{#StageDir}\bin\OrchardManager.exe"; DestDir: "{app}\bin"; DestName: "WsmManager.exe"; Flags: ignoreversion; Check: OldUpdaterRestarts

[InstallDelete]
; The programs and files under their names before the rename.
Type: files; Name: "{app}\bin\wsmd.exe"
Type: files; Name: "{app}\bin\WsmManager.exe"
Type: files; Name: "{app}\bin\wsm.exe"
Type: files; Name: "{app}\bin\wsmlaunch.exe"
Type: files; Name: "{app}\ui\wsm.png"
Type: filesandordirs; Name: "{app}\src\wsm-guest"

[Run]
; Moved by an update: whoever started it restarts Orchard in the old folder, which is gone.
Filename: "{app}\bin\OrchardManager.exe"; Flags: nowait; Check: MovedSilently

#ifndef UpgradeSmokeTest
[Tasks]
Name: "desktopicon"; Description: "Create a desktop shortcut"; GroupDescription: "Additional shortcuts:"; Flags: unchecked
[InstallDelete]
; WSM's own shortcuts: Orchard's replace them.
Type: files; Name: "{autoprograms}\WSM.lnk"
Type: files; Name: "{autodesktop}\WSM.lnk"
[Icons]
Name: "{autoprograms}\Orchard"; Filename: "{app}\bin\OrchardManager.exe"; WorkingDir: "{app}\bin"
Name: "{autodesktop}\Orchard"; Filename: "{app}\bin\OrchardManager.exe"; WorkingDir: "{app}\bin"; Tasks: desktopicon
[Run]
Filename: "{app}\bin\OrchardManager.exe"; Description: "Open Orchard"; Flags: nowait postinstall skipifsilent unchecked
#endif

[Code]
var
  ConfirmedDirectory: String;
  RegisteredDirectory: String;
  // Uninstall: the user chose to delete the macOS runtime and every Orchard folder (#85).
  RemoveAllData: Boolean;
  CleanupFailed: Boolean;
  // The installation in the folder from before the rename, until it has moved to {app}.
  MoveFrom: String;
  Moved: Boolean;
  // Before installing: bin\WsmManager.exe was there (a build from before the rename).
  HadOldManager: Boolean;

function NormalPath(Path: String): String;
begin
  Result := Lowercase(RemoveBackslashUnlessRoot(ExpandFileName(Path)));
end;

// Where the installation is now: its old folder until it has moved.
function InstallDir: String;
begin
  if MoveFrom <> '' then Result := MoveFrom else Result := ExpandConstant('{app}');
end;

function ExistingInstallation: Boolean;
begin
  Result := FileExists(InstallDir + '\bin\orchardd.exe') or FileExists(InstallDir + '\bin\wsmd.exe') or
    FileExists(InstallDir + '\bin\OrchardManager.exe') or FileExists(InstallDir + '\bin\WsmManager.exe') or
    ((RegisteredDirectory <> '') and
     (NormalPath(RegisteredDirectory) = NormalPath(ExpandConstant('{app}'))));
end;

procedure InitializeWizard;
var
  Key, Id: String;
begin
  Id := '{#AppIdValue}';
  StringChangeEx(Id, '{{', '{', True);
  Key := 'Software\Microsoft\Windows\CurrentVersion\Uninstall\' + Id + '_is1';
  if not RegQueryStringValue(HKCU, Key, 'Inno Setup: App Path', RegisteredDirectory) then
    RegQueryStringValue(HKLM, Key, 'Inno Setup: App Path', RegisteredDirectory);
  // In the folder from before the rename: it moves (see the top of this file).
  if (RegisteredDirectory <> '') and
     (NormalPath(RegisteredDirectory) = NormalPath(ExpandConstant('{#OldDefaultDir}'))) and
     not DirExists(ExpandConstant('{#NewDefaultDir}')) and
     (not WizardSilent or (ExpandConstant('{param:MOVE|0}') = '1')) then begin
    MoveFrom := RemoveBackslashUnlessRoot(RegisteredDirectory);
    RegisteredDirectory := ExpandConstant('{#NewDefaultDir}');
    WizardForm.DirEdit.Text := RegisteredDirectory;
  end else if (RegisteredDirectory <> '') and
     (NormalPath(RegisteredDirectory) = NormalPath(ExpandConstant('{#OldDefaultDir}'))) and
     not DirExists(RegisteredDirectory) and
     (FileExists(ExpandConstant('{#NewDefaultDir}\bin\orchardd.exe')) or
      FileExists(ExpandConstant('{#NewDefaultDir}\bin\OrchardManager.exe')) or
      FileExists(ExpandConstant('{#NewDefaultDir}\bin\wsmd.exe')) or
      FileExists(ExpandConstant('{#NewDefaultDir}\bin\WsmManager.exe'))) then begin
    // Moved already, but the registry still names the old folder (setup stopped after the move,
    // or its registry writes didn't stick): update the moved installation, rather than starting
    // an empty one in the old folder.
    RegisteredDirectory := ExpandConstant('{#NewDefaultDir}');
    WizardForm.DirEdit.Text := RegisteredDirectory;
  end;
end;

function OldUpdaterRestarts: Boolean;
begin
  Result := WizardSilent and HadOldManager and not Moved;
end;

function MovedSilently: Boolean;
begin
  Result := WizardSilent and Moved;
end;

function NextButtonClick(CurPageID: Integer): Boolean;
begin
  Result := True;
  if CurPageID <> wpReady then exit;
  if (RegisteredDirectory <> '') and
     (NormalPath(RegisteredDirectory) <> NormalPath(ExpandConstant('{app}'))) then begin
    SuppressibleMsgBox('Orchard (or WSM) is already installed at ' + InstallDir + '.' + #13#10 +
      'Update that installation to keep using its macOS runtime and avoid running conflicting copies.',
      mbError, MB_OK, IDOK);
    Result := False;
    exit;
  end;
  if ExistingInstallation and (ConfirmedDirectory <> NormalPath(ExpandConstant('{app}'))) then begin
    if WizardSilent then
      Result := ExpandConstant('{param:UPGRADE|0}') = '1'
    else
      Result := MsgBox('An existing installation of Orchard or WSM was found.' + #13#10#13#10 +
        'Update or repair it by replacing its program files?' + #13#10#13#10 +
        'Your macOS runtime, installed Mac apps, passwords and settings will be kept.' + #13#10 +
        'Orchard and its background service will close during the update. Stop the macOS runtime in Settings first.',
        mbConfirmation, MB_YESNO or MB_DEFBUTTON1) = IDYES;
    if Result then ConfirmedDirectory := NormalPath(ExpandConstant('{app}'));
  end;
end;

function FileInUse(const FileName: String): Boolean;
var
  Stream: TFileStream;
begin
  Result := False;
  if not FileExists(FileName) then exit;
  try
    Stream := TFileStream.Create(FileName, fmOpenReadWrite or fmShareDenyNone);
    Stream.Free;
  except
    Result := True;
  end;
end;

// The macOS runtime (QEMU) or reims-ctl of this installation is running.
function RuntimeRunning: Boolean;
begin
  Result := FileInUse(InstallDir + '\runtime\reims-ctl\qemu\current\bin\qemu-system-x86_64.exe') or
     FileInUse(InstallDir + '\runtime\reims-ctl\qemu\current\bin\qemu-system-x86_64w.exe') or
     FileInUse(InstallDir + '\runtime\reims-ctl\qemu\current\bin\qemu-img.exe') or
     FileInUse(InstallDir + '\cache\cargo\bin\reims-ctl.exe') or
     FileInUse(InstallDir + '\cache\cargo\bin\reims-util.exe');
end;

// This installation's programs only, matched by path. WithRuntime also stops its QEMU and
// reims-ctl: a power cut for macOS, so only for an uninstall the user agreed to.
function CloseInstallationPrograms(WithRuntime: Boolean): Boolean;
var
  Locator, Services, Processes, Process: Variant;
  I, Code: Integer;
  FileName, AppDir, Query: String;
begin
  Result := False;
  AppDir := NormalPath(InstallDir) + '\';
  Query := 'Name="orchardd.exe" OR Name="OrchardManager.exe" OR Name="orchard.exe" OR Name="orchardlaunch.exe"' +
    ' OR Name="wsmd.exe" OR Name="WsmManager.exe" OR Name="wsm.exe" OR Name="wsmlaunch.exe"';
  if WithRuntime then
    Query := Query + ' OR Name="qemu-system-x86_64.exe" OR Name="qemu-system-x86_64w.exe" OR Name="qemu-img.exe"' +
      ' OR Name="reims-ctl.exe" OR Name="reims-util.exe"';
  try
    Locator := CreateOleObject('WbemScripting.SWbemLocator');
    Services := Locator.ConnectServer('', 'root\CIMV2');
    Processes := Services.ExecQuery('SELECT ExecutablePath, ProcessId FROM Win32_Process WHERE ' + Query);
    for I := 0 to Processes.Count - 1 do begin
      Process := Processes.ItemIndex(I);
      if not VarIsNull(Process.ExecutablePath) then begin
        FileName := NormalPath(Process.ExecutablePath);
        if (ExtractFilePath(FileName) = AppDir + 'bin\') or
           (WithRuntime and (Copy(FileName, 1, Length(AppDir)) = AppDir)) then begin
          Log('Closing this installation''s Orchard program: ' + FileName);
          Code := Process.Terminate(0);
          if Code <> 0 then exit;
        end;
      end;
    end;
    Result := True;
  except
    Log('Could not close Orchard programs automatically: ' + GetExceptionMessage);
  end;
end;

function CloseInstalledPrograms: Boolean;
begin
  Result := CloseInstallationPrograms(False);
end;

// Waits up to 2 s for the closed programs to let go of their files.
function ProgramsClosed: Boolean;
var
  I: Integer;
begin
  Result := True;
  for I := 0 to 19 do begin
    if not FileInUse(InstallDir + '\bin\orchardd.exe') and not FileInUse(InstallDir + '\bin\wsmd.exe') and
       not FileInUse(InstallDir + '\bin\OrchardManager.exe') and not FileInUse(InstallDir + '\bin\WsmManager.exe') and
       not FileInUse(InstallDir + '\bin\orchard.exe') and not FileInUse(InstallDir + '\bin\wsm.exe') and
       not FileInUse(InstallDir + '\bin\orchardlaunch.exe') and not FileInUse(InstallDir + '\bin\wsmlaunch.exe') then exit;
    Sleep(100);
  end;
  Result := False;
end;

function PrepareToInstall(var NeedsRestart: Boolean): String;
begin
  Result := '';
  if not ExistingInstallation then exit;
  if ConfirmedDirectory <> NormalPath(ExpandConstant('{app}')) then begin
    Result := 'The update was not confirmed. Existing files have not been replaced.';
    exit;
  end;
  if RuntimeRunning then begin
    Result := 'The macOS runtime or its installation is still running. Save your Mac documents, stop macOS in Orchard Settings and close setup, then try again. Nothing has been replaced.';
    exit;
  end;
  if not CloseInstalledPrograms then begin
    Result := 'Close Orchard and its background service, then try again. Nothing has been replaced.';
    exit;
  end;
  if not ProgramsClosed then begin
    Result := 'Orchard is still closing. Please try again in a moment. Nothing has been replaced.';
    exit;
  end;
  HadOldManager := FileExists(InstallDir + '\bin\WsmManager.exe');
  if MoveFrom <> '' then begin
    if not RenameFile(MoveFrom, ExpandConstant('{app}')) then begin
      Result := 'Orchard couldn''t move its folder from ' + MoveFrom + ' to ' + ExpandConstant('{app}') + '.' + #13#10 +
        'Close File Explorer windows and programs using files in it, then try again. Nothing has been replaced.';
      exit;
    end;
    Log('Moved ' + MoveFrom + ' to ' + ExpandConstant('{app}'));
    MoveFrom := '';
    Moved := True;
  end;
end;

function UpdateReadyMemo(Space, NewLine, MemoUserInfoInfo, MemoDirInfo, MemoTypeInfo,
  MemoComponentsInfo, MemoGroupInfo, MemoTasksInfo: String): String;
begin
  Result := MemoDirInfo;
  if ExistingInstallation then
    Result := 'Update/repair the existing program files (Orchard replaces WSM).' + NewLine +
      'Keep the macOS runtime, Mac apps and settings.' + NewLine + NewLine + Result;
  Result := Result + NewLine + MemoGroupInfo + NewLine + MemoTasksInfo;
end;

// ---------------------------------------------------------------- uninstall (#85)
// Inno removes only the files it installed. Orchard's data (runtime\, cache\, logs\, fs\), folders on
// another drive behind "Choose storage location" junctions, app shortcuts and file associations
// are handled by "orchard.exe uninstall-cleanup", which never follows a link and deletes a link's
// target only when it is exactly the folder Orchard created there. docs/UNINSTALL.md lists it all.

function UninstallParam(const Name: String): Boolean;
var
  I: Integer;
begin
  Result := False;
  for I := 1 to ParamCount do
    if (CompareText(ParamStr(I), Name) = 0) or (CompareText(ParamStr(I), Name + '=1') = 0) then Result := True;
end;

function InitializeUninstall: Boolean;
var
  Choice: Integer;
begin
  Result := False;
  // Stopping QEMU is a power cut for macOS: a silent uninstall does it, otherwise only when asked.
  if RuntimeRunning and not UninstallSilent then
    if MsgBox('macOS is still running from this Orchard installation.' + #13#10#13#10 +
      'Best: select No, save your work in Mac apps, shut macOS down in Orchard, then uninstall again.' + #13#10#13#10 +
      'Stop macOS now and continue? Unsaved work in Mac apps is lost.',
      mbConfirmation, MB_YESNO or MB_DEFBUTTON2) <> IDYES then exit;
  // Silent uninstalls (winget) keep the data unless /REMOVEDATA is given.
  if UninstallSilent then
    RemoveAllData := UninstallParam('/REMOVEDATA')
  else begin
    Choice := MsgBox('Keep your macOS runtime, Mac apps and settings?' + #13#10#13#10 +
      'Yes: keep them. Reinstalling Orchard into the same folder continues where you left off. They take 20 GB or more.' + #13#10#13#10 +
      'No: delete everything: the macOS disk and the Mac apps and files in it, downloaded installers, settings and logs, ' +
      'including Orchard''s folders on another drive chosen with "Choose storage location".' + #13#10#13#10 +
      'Cancel: don''t uninstall.', mbConfirmation, MB_YESNOCANCEL or MB_DEFBUTTON1);
    if Choice = IDCANCEL then exit;
    RemoveAllData := Choice = IDNO;
    if RemoveAllData and (MsgBox('Permanently delete the macOS runtime and all Orchard data? This can''t be undone.',
        mbConfirmation, MB_YESNO or MB_DEFBUTTON2) <> IDYES) then exit;
  end;
  Result := True;
end;

procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
var
  Code, I: Integer;
  Params: String;
begin
  if CurUninstallStep = usUninstall then begin
    // Before Inno removes the program files: orchard.exe is still there to run.
    if not CloseInstallationPrograms(True) or not ProgramsClosed then
      Log('Some Orchard programs were still running at uninstall');
    for I := 0 to 49 do
      if RuntimeRunning then Sleep(100);
    Params := 'uninstall-cleanup "' + ExpandConstant('{app}') + '"';
    if RemoveAllData then Params := Params + ' --remove-data';
    if not Exec(ExpandConstant('{app}\bin\orchard.exe'), Params, ExpandConstant('{app}\bin'), SW_HIDE,
                ewWaitUntilTerminated, Code) or (Code <> 0) then begin
      Log('orchard.exe ' + Params + ' failed: ' + IntToStr(Code));
      CleanupFailed := True;
    end;
  end else if CurUninstallStep = usPostUninstall then begin
    // Only removes {app} when empty: it may hold files Orchard never created.
    RemoveDir(ExpandConstant('{app}'));
    if UninstallSilent then exit;
    if CleanupFailed then
      MsgBox('Orchard was uninstalled, but some of its files, shortcuts or settings couldn''t be removed.' + #13#10 +
        'What is left is listed in ' + ExpandConstant('{%TEMP}') + '\Orchard-uninstall.txt (if it exists) and described in ' +
        'docs/UNINSTALL.md in the source.', mbInformation, MB_OK)
    else if not RemoveAllData then
      MsgBox('Orchard was uninstalled. Your macOS runtime, Mac apps and settings were kept in ' + ExpandConstant('{app}') +
        ' (and in the storage location you chose, if you chose one).' + #13#10#13#10 +
        'Reinstall Orchard into the same folder to use them again, or delete them as described in docs/UNINSTALL.md ' +
        'in the source.', mbInformation, MB_OK);
  end;
end;
