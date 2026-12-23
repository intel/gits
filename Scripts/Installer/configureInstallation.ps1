# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

param(
    [Parameter(Mandatory = $true)]
    [string]$InstallDirectory
)

$ErrorActionPreference = 'Stop'
$placeholder = '${Gits_install_dir}'
$configFiles = Get-ChildItem -LiteralPath $InstallDirectory | ForEach-Object {
    if (-not $_.PSIsContainer) {
        $_
    } elseif ($_.Name -ne 'dump') {
        Get-ChildItem -LiteralPath $_.FullName -Recurse -File
    }
} | Where-Object { $_.Name -in @('gits_config.yml', 'gits_config.txt') }

if (-not $configFiles) {
    throw 'No GITS configuration files were found.'
}

$replacements = 0
foreach ($configFile in $configFiles) {
    $bytes = [System.IO.File]::ReadAllBytes($configFile.FullName)
    $hasBom = $bytes.Length -ge 3 -and $bytes[0] -eq 0xEF -and
        $bytes[1] -eq 0xBB -and $bytes[2] -eq 0xBF
    $encoding = New-Object System.Text.UTF8Encoding($hasBom, $true)
    $content = [System.IO.File]::ReadAllText($configFile.FullName, $encoding)
    if ($content.Contains($placeholder)) {
        $replacements++
    }
    if ($configFile.Extension -eq '.txt') {
        $replacement = $InstallDirectory.Replace('\', '\\')
    } else {
        $replacement = $InstallDirectory.Replace("'", "''")
    }
    $content = $content.Replace($placeholder, $replacement)
    [System.IO.File]::WriteAllText($configFile.FullName, $content, $encoding)
}
if ($replacements -eq 0) {
    throw 'The GITS configuration files do not contain installation path placeholders.'
}