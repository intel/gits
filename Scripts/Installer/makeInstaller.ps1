# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

param(
    [Parameter(Mandatory = $true)]
    [ValidateSet('x64', 'x86')]
    [string]$Architecture,
    [Parameter(Mandatory = $true)]
    [string]$StageDirectory,
    [string]$PackageLabel = '',
    [string]$OutputDirectory = ''
)

$ErrorActionPreference = 'Stop'
if (-not $OutputDirectory) {
    $OutputDirectory = Join-Path $PSScriptRoot 'Output'
}
$stage = (Resolve-Path -LiteralPath $StageDirectory).Path
$playerConfig = Join-Path $stage 'Player\gits_config.yml'
if (-not (Test-Path -LiteralPath $playerConfig -PathType Leaf) -or
    -not ([System.IO.File]::ReadAllText($playerConfig).Contains('${Gits_install_dir}'))) {
    throw 'The staged player config must contain ${Gits_install_dir}; stage with SKIP_INSTALL_PATH=ON.'
}

$player = Join-Path $stage 'Player\gitsPlayer.exe'
if (-not (Test-Path -LiteralPath $player -PathType Leaf)) {
    throw 'The staged GITS player is required to determine the package version.'
}
$playerVersion = & $player --version
if ($LASTEXITCODE -ne 0) {
    throw "Could not determine the staged GITS player version: $playerVersion"
}
if ("$playerVersion" -match 'gitsPlayer version (\d+)\.(\d+)\.(\d+)(-dev(?:\+([0-9A-Za-z.-]+))?)?\s+(x64|x86)\b') {
    $versionNumbers = @([int]$Matches[1], [int]$Matches[2], [int]$Matches[3], 0)
    $displayVersion = "$($Matches[1]).$($Matches[2]).$($Matches[3])$($Matches[4])"
    $playerArchitecture = $Matches[6]
    if ($Matches[4]) {
        $detectedLabel = if ($Matches[5]) { "GITS_development_$($Matches[5])" } else { 'GITS_development' }
    } else {
        $detectedLabel = "GITS_$displayVersion"
    }
} else {
    throw "Could not determine the version and architecture from the staged GITS player: $playerVersion"
}
if ($playerArchitecture -ne $Architecture) {
    throw "The staged player is $playerArchitecture, not $Architecture."
}
if ($versionNumbers | Where-Object { $_ -lt 0 -or $_ -gt 65535 }) {
    throw 'Each version component must be between 0 and 65535.'
}
if ($PackageLabel -and $PackageLabel -cne $detectedLabel) {
    throw "Package label '$PackageLabel' does not match the staged player label '$detectedLabel'."
}

$compilerPaths = @()
$compilerPaths += @(Get-Command ISCC.exe -All -ErrorAction SilentlyContinue | ForEach-Object { $_.Source })
$compilerPaths += @("${env:ProgramFiles(x86)}\Inno Setup 7\ISCC.exe",
    "$env:ProgramFiles\Inno Setup 7\ISCC.exe", "$env:LOCALAPPDATA\Programs\Inno Setup 7\ISCC.exe")
$innoCompiler = $null
foreach ($compiler in $compilerPaths) {
    if (Test-Path -LiteralPath $compiler -PathType Leaf) {
        try {
            $compilerVersion = & $compiler --version 2>$null
            if ($LASTEXITCODE -eq 0 -and "$compilerVersion" -match '^7\.') {
                $innoCompiler = $compiler
                break
            }
        } catch { }
    }
}
if (-not $innoCompiler) {
    throw 'Inno Setup 7 is required. Install it or add its ISCC.exe to PATH.'
}

$env:GITS_PACKAGE_VERSION = $versionNumbers -join '.'
$env:GITS_PACKAGE_DISPLAY_VERSION = $displayVersion
$env:GITS_PACKAGE_NAME = "${detectedLabel}_$Architecture"
$env:GITS_PACKAGE_ARCH = $Architecture
$env:GITS_PACKAGE_DIRECTORY = $stage
$env:GITS_INNO_COMPILER = $innoCompiler

& cpack --config (Join-Path $PSScriptRoot 'CPackConfig.cmake') -B $OutputDirectory
if ($LASTEXITCODE -ne 0) {
    throw "CPack failed with exit code $LASTEXITCODE."
}