; ===================== begin_copyright_notice ============================
;
; Copyright (C) 2023-2026 Intel Corporation
;
; SPDX-License-Identifier: MIT
;
; ===================== end_copyright_notice ==============================

[LangOptions]
DialogFontName=Segoe UI
DialogFontSize=10

[Files]
Source: "{#GitsConfigScript}"; Flags: dontcopy

[Icons]
Name: "{autoprograms}\{#GitsFullFolder}\GITS Studio"; Filename: "{app}\gitsStudio.exe"; WorkingDir: "{app}"; Flags: createonlyiffileexists
Name: "{autoprograms}\{#GitsFullFolder}\GITS Launcher"; Filename: "{app}\gitsLauncher.exe"; WorkingDir: "{app}"; Flags: createonlyiffileexists

[Tasks]
#if GitsHasNewLayer
Name: "registervulkanlayer"; Description: "Register the Vulkan GITS recorder layer for the current user"
#endif

[Registry]
#if GitsHasNewLayer
Root: HKCU; Subkey: "SOFTWARE\Khronos\Vulkan\ExplicitLayers"; ValueType: dword; ValueName: "{app}\Recorder\VulkanLayer\VkLayer_vulkan_GITS_recorder.json"; ValueData: 0; Flags: uninsdeletevalue; Tasks: registervulkanlayer; Check: HasNewLayer
#endif
Root: HKCU; Subkey: "Software\Classes\.gits"; ValueType: string; ValueName: ""; ValueData: "GITSLauncher.gits"; Check: HasLauncher
Root: HKCU; Subkey: "Software\Classes\GITSLauncher.gits"; ValueType: string; ValueName: ""; ValueData: "GITS Stream"; Check: HasLauncher
Root: HKCU; Subkey: "Software\Classes\GITSLauncher.gits\DefaultIcon"; ValueType: string; ValueName: ""; ValueData: "{app}\gitsLauncher.exe,1"; Check: HasLauncher
Root: HKCU; Subkey: "Software\Classes\GITSLauncher.gits\Shell\Open\Command"; ValueType: string; ValueName: ""; ValueData: """{app}\gitsLauncher.exe"" ""%1"""; Check: HasLauncher
Root: HKCU; Subkey: "Software\Classes\.gits2"; ValueType: string; ValueName: ""; ValueData: "GITSLauncher.gits2"; Check: HasLauncher
Root: HKCU; Subkey: "Software\Classes\GITSLauncher.gits2"; ValueType: string; ValueName: ""; ValueData: "GITS Stream"; Check: HasLauncher
Root: HKCU; Subkey: "Software\Classes\GITSLauncher.gits2\DefaultIcon"; ValueType: string; ValueName: ""; ValueData: "{app}\gitsLauncher.exe,1"; Check: HasLauncher
Root: HKCU; Subkey: "Software\Classes\GITSLauncher.gits2\Shell\Open\Command"; ValueType: string; ValueName: ""; ValueData: """{app}\gitsLauncher.exe"" ""%1"""; Check: HasLauncher
Root: HKCU; Subkey: "Software\Classes\Applications\gitsLauncher.exe"; ValueType: string; ValueName: "FriendlyAppName"; ValueData: "GITS Launcher"; Check: HasLauncher
Root: HKCU; Subkey: "Software\Classes\Applications\gitsLauncher.exe\shell\open\command"; ValueType: string; ValueName: ""; ValueData: """{app}\gitsLauncher.exe"" ""%1"""; Check: HasLauncher

[Code]
const
  UninstallKey = 'Software\Microsoft\Windows\CurrentVersion\Uninstall';

  ClassesKey = 'Software\Classes\';

function HasNewLayer: Boolean;
begin
  Result := FileExists(ExpandConstant('{app}\Recorder\VulkanLayer\VkLayer_vulkan_GITS_recorder.json'));
end;

function HasLauncher: Boolean;
begin
  Result := FileExists(ExpandConstant('{app}\gitsLauncher.exe'));
end;

function RegisteredGitsUninstaller(const Directory: String): String;
var
  Names: TArrayOfString;
  Index: Integer;
  Key, Location, Publisher, Command, Expected: String;
begin
  Result := '';
  Expected := AddBackslash(Directory) + 'unins000.exe';
  if not FileExists(Expected) or not RegGetSubkeyNames(HKA, UninstallKey, Names) then
    Exit;
  for Index := 0 to GetArrayLength(Names) - 1 do begin
    if Pos('GITS-Inno-', Names[Index]) <> 1 then
      Continue;
    Key := UninstallKey + '\' + Names[Index];
    if RegQueryStringValue(HKA, Key, 'Publisher', Publisher) and (Publisher = 'Intel') and
       RegQueryStringValue(HKA, Key, 'InstallLocation', Location) and
       (CompareText(AddBackslash(Location), AddBackslash(Directory)) = 0) and
       RegQueryStringValue(HKA, Key, 'UninstallString', Command) and
       (CompareText(RemoveQuotes(Command), Expected) = 0) then begin
      Result := Expected;
      Exit;
    end;
  end;
end;

function PrepareToInstall(var NeedsRestart: Boolean): String;
var
  FindRec: TFindRec;
  Uninstaller: String;
  ExitCode, Attempt: Integer;
begin
  Result := '';
  if not WizardSilent then
    Uninstaller := RegisteredGitsUninstaller(WizardDirValue);
  if Uninstaller <> '' then begin
    if SuppressibleMsgBox('Uninstall the existing GITS installation in ' + WizardDirValue +
      ' before installing this build? Changes to installed files will be lost.',
      mbConfirmation, MB_YESNO or MB_DEFBUTTON2, IDNO) <> IDYES then begin
      Result := 'Choose a different directory or uninstall the existing GITS installation first.';
      Exit;
    end;
    if not Exec(Uninstaller, '/VERYSILENT /SUPPRESSMSGBOXES /NORESTART', '', SW_HIDE,
      ewWaitUntilTerminated, ExitCode) or (ExitCode <> 0) then begin
      Result := 'GITS could not be uninstalled. Close all GITS applications and try again.';
      Exit;
    end;
    for Attempt := 1 to 50 do begin
      if not FileExists(Uninstaller) then
        Break;
      Sleep(100);
    end;
  end;
  if not DirExists(WizardDirValue) then
    Exit;
  if not FindFirst(AddBackslash(WizardDirValue) + '*', FindRec) then begin
    Result := 'Setup could not inspect the destination. Choose another directory.';
    Exit;
  end;
  try
    repeat
      if (FindRec.Name = '.') or (FindRec.Name = '..') then
        Continue;
      if (CompareText(FindRec.Name, 'dump') = 0) and
         DirExists(AddBackslash(WizardDirValue) + FindRec.Name) then
        Continue;
      Result := 'Setup requires an empty directory except for the dump folder. ' +
        'Move any other files or choose another directory.';
      Exit;
    until not FindNext(FindRec);
  finally
    FindClose(FindRec);
  end;
end;

procedure CurStepChanged(CurStep: TSetupStep);
var
  ExitCode: Integer;
begin
  if CurStep = ssPostInstall then begin
    ExtractTemporaryFile('configureInstallation.ps1');
    if not Exec(ExpandConstant('{sys}\WindowsPowerShell\v1.0\powershell.exe'),
      '-NoProfile -NonInteractive -ExecutionPolicy Bypass -File "' +
      ExpandConstant('{tmp}\configureInstallation.ps1') + '" -InstallDirectory "' +
      ExpandConstant('{app}') + '"', '', SW_HIDE, ewWaitUntilTerminated, ExitCode) then
      RaiseException('Could not start GITS configuration.')
    else if ExitCode <> 0 then
      RaiseException('Could not configure GITS for the installation directory.');
  end;
end;

procedure RemoveAssociation(const Extension, ProgId: String);
var
  Command, CurrentValue: String;
begin
  Command := '"' + ExpandConstant('{app}\gitsLauncher.exe') + '" "%1"';
  if RegQueryStringValue(HKCU, ClassesKey + ProgId + '\Shell\Open\Command', '', CurrentValue) and
    (CurrentValue = Command) then begin
    if RegQueryStringValue(HKCU, ClassesKey + Extension, '', CurrentValue) and (CurrentValue = ProgId) then
      RegDeleteValue(HKCU, ClassesKey + Extension, '');
    RegDeleteKeyIncludingSubkeys(HKCU, ClassesKey + ProgId);
  end;
end;

procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
var
  Command, CurrentValue: String;
begin
  if CurUninstallStep = usUninstall then begin
    RemoveAssociation('.gits', 'GITSLauncher.gits');
    RemoveAssociation('.gits2', 'GITSLauncher.gits2');
    Command := '"' + ExpandConstant('{app}\gitsLauncher.exe') + '" "%1"';
    if RegQueryStringValue(HKCU, ClassesKey + 'Applications\gitsLauncher.exe\shell\open\command', '', CurrentValue) and
      (CurrentValue = Command) then
      RegDeleteKeyIncludingSubkeys(HKCU, ClassesKey + 'Applications\gitsLauncher.exe');
  end;
end;