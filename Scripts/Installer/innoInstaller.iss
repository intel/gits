; ===================== begin_copyright_notice ============================
;
; Copyright (C) 2023-2026 Intel Corporation
;
; SPDX-License-Identifier: MIT
;
; ===================== end_copyright_notice ==============================

[Files]
Source: "{#GitsConfigScript}"; Flags: dontcopy

[Tasks]
#if GitsHasNewLayer
Name: "registervulkanlayer"; Description: "Register the Vulkan GITS recorder layer alongside the VulkanLegacy layer"
#endif

[Registry]
Root: HKLM; Subkey: "SOFTWARE\Khronos\Vulkan\ExplicitLayers"; ValueType: dword; ValueName: "{app}\Recorder\VulkanLayerLegacy\VkLayer_vulkan_GITS_recorder_legacy.json"; ValueData: 0; Flags: uninsdeletevalue; Check: HasLegacyLayer
#if GitsHasNewLayer
Root: HKLM; Subkey: "SOFTWARE\Khronos\Vulkan\ExplicitLayers"; ValueType: dword; ValueName: "{app}\Recorder\VulkanLayer\VkLayer_vulkan_GITS_recorder.json"; ValueData: 0; Flags: uninsdeletevalue; Tasks: registervulkanlayer; Check: HasNewLayer
#endif
Root: HKCR; Subkey: ".gits"; ValueType: string; ValueName: ""; ValueData: "GITSLauncher.gits"; Check: HasLauncher
Root: HKCR; Subkey: "GITSLauncher.gits"; ValueType: string; ValueName: ""; ValueData: "GITS Stream"; Check: HasLauncher
Root: HKCR; Subkey: "GITSLauncher.gits\DefaultIcon"; ValueType: string; ValueName: ""; ValueData: "{app}\gitsLauncher.exe,1"; Check: HasLauncher
Root: HKCR; Subkey: "GITSLauncher.gits\Shell\Open\Command"; ValueType: string; ValueName: ""; ValueData: """{app}\gitsLauncher.exe"" ""%1"""; Check: HasLauncher
Root: HKCR; Subkey: ".gits2"; ValueType: string; ValueName: ""; ValueData: "GITSLauncher.gits2"; Check: HasLauncher
Root: HKCR; Subkey: "GITSLauncher.gits2"; ValueType: string; ValueName: ""; ValueData: "GITS Stream"; Check: HasLauncher
Root: HKCR; Subkey: "GITSLauncher.gits2\DefaultIcon"; ValueType: string; ValueName: ""; ValueData: "{app}\gitsLauncher.exe,1"; Check: HasLauncher
Root: HKCR; Subkey: "GITSLauncher.gits2\Shell\Open\Command"; ValueType: string; ValueName: ""; ValueData: """{app}\gitsLauncher.exe"" ""%1"""; Check: HasLauncher
Root: HKCR; Subkey: "Applications\gitsLauncher.exe"; ValueType: string; ValueName: "FriendlyAppName"; ValueData: "GITS Launcher"; Check: HasLauncher
Root: HKCR; Subkey: "Applications\gitsLauncher.exe\shell\open\command"; ValueType: string; ValueName: ""; ValueData: """{app}\gitsLauncher.exe"" ""%1"""; Check: HasLauncher

[Code]
function HasLegacyLayer: Boolean;
begin
  Result := FileExists(ExpandConstant('{app}\Recorder\VulkanLayerLegacy\VkLayer_vulkan_GITS_recorder_legacy.json'));
end;

function HasNewLayer: Boolean;
begin
  Result := FileExists(ExpandConstant('{app}\Recorder\VulkanLayer\VkLayer_vulkan_GITS_recorder.json'));
end;

function HasLauncher: Boolean;
begin
  Result := FileExists(ExpandConstant('{app}\gitsLauncher.exe'));
end;

function PrepareToInstall(var NeedsRestart: Boolean): String;
var
  FindRec: TFindRec;
begin
  Result := '';
  if FileExists(ExpandConstant('{app}\Uninstall.exe')) then
    Result := 'An installation already exists in this directory. Uninstall it first or choose another directory.'
  else if FindFirst(ExpandConstant('{app}\unins*.exe'), FindRec) then begin
    FindClose(FindRec);
    Result := 'An installation already exists in this directory. Uninstall it first or choose another directory.';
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
  if RegQueryStringValue(HKCR, ProgId + '\Shell\Open\Command', '', CurrentValue) and
    (CurrentValue = Command) then begin
    if RegQueryStringValue(HKCR, Extension, '', CurrentValue) and (CurrentValue = ProgId) then
      RegDeleteValue(HKCR, Extension, '');
    RegDeleteKeyIncludingSubkeys(HKCR, ProgId);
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
    if RegQueryStringValue(HKCR, 'Applications\gitsLauncher.exe\shell\open\command', '', CurrentValue) and
      (CurrentValue = Command) then
      RegDeleteKeyIncludingSubkeys(HKCR, 'Applications\gitsLauncher.exe');
  end;
end;