# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

param(
    [switch]$BuildInstaller,
    [switch]$TestInstall
)

$ErrorActionPreference = 'Stop'
if ($TestInstall -and -not $BuildInstaller) {
    throw 'TestInstall requires BuildInstaller.'
}
$testRoot = Join-Path ([System.IO.Path]::GetTempPath()) ("gits installer test $([guid]::NewGuid())")
$installDirectory = Join-Path $testRoot "GITS user's installation"
try {
    $null = New-Item -ItemType Directory -Path $installDirectory
    $yamlPath = Join-Path $installDirectory 'gits_config.yml'
    $textPath = Join-Path $installDirectory 'gits_config.txt'
    $utf8WithBom = New-Object System.Text.UTF8Encoding($true)
    $utf8WithoutBom = New-Object System.Text.UTF8Encoding($false)
    [System.IO.File]::WriteAllText($yamlPath, 'InstallationPath: ''${Gits_install_dir}\Recorder''', $utf8WithBom)
    [System.IO.File]::WriteAllText($textPath, 'path=${Gits_install_dir}\Recorder', $utf8WithoutBom)

    $innoHooks = Get-Content -LiteralPath (Join-Path $PSScriptRoot 'innoInstaller.iss') -Raw
    foreach ($app in @('Studio', 'Launcher')) {
        $shortcut = 'Name: "{autoprograms}\{#GitsFullFolder}\GITS ' + $app + '"; Filename: "{app}\gits' + $app + '.exe"'
        if (-not $innoHooks.Contains($shortcut)) {
            throw "Missing versioned Start menu shortcut for GITS $app."
        }
    }

    if ($BuildInstaller) {
        $playerDirectory = Join-Path $installDirectory 'Player'
        $null = New-Item -ItemType Directory -Path $playerDirectory
        Copy-Item -LiteralPath $yamlPath -Destination (Join-Path $playerDirectory 'gits_config.yml')
        $payloadPath = Join-Path $playerDirectory 'gitsPlayer.exe'
        $playerSource = @'
public class TestPlayer {
    public static void Main() {
        System.Console.WriteLine("gitsPlayer version " +
            System.Environment.GetEnvironmentVariable("GITS_TEST_VERSION") + " " +
            System.Environment.GetEnvironmentVariable("GITS_TEST_ARCH"));
    }
}
'@
        Add-Type -TypeDefinition $playerSource -OutputAssembly $payloadPath -OutputType ConsoleApplication
        $payloadHash = (Get-FileHash -LiteralPath $payloadPath).Hash
        Copy-Item -LiteralPath $payloadPath -Destination (Join-Path $installDirectory 'gitsLauncher.exe')
        $layerDirectory = Join-Path $installDirectory 'Recorder\VulkanLayer'
        $null = New-Item -ItemType Directory -Path $layerDirectory
        [System.IO.File]::WriteAllText((Join-Path $layerDirectory 'VkLayer_vulkan_GITS_recorder.json'), '{}')
        $outputDirectory = Join-Path $testRoot 'output'
        $cases = @(
            @{ Architecture = 'x64'; Version = '3.0.12'; Label = ''; FileVersion = '3.0.12.0'; Name = 'GITS_3.0.12_x64' },
            @{ Architecture = 'x86'; Version = '3.0.999-dev+pr-456.sha-abc1234'; Label = 'Nightly_456'; FileVersion = '3.0.999.0'; Name = 'Nightly_456_x86' }
        )
        foreach ($case in $cases) {
            $architecture = $case.Architecture
            $env:GITS_TEST_VERSION = $case.Version
            $env:GITS_TEST_ARCH = $architecture
            $displayVersion = if ($case.Display) { $case.Display } else { $case.Version }
            & (Join-Path $PSScriptRoot 'makeInstaller.ps1') -Architecture $architecture `
                -StageDirectory $installDirectory -PackageLabel $case.Label -OutputDirectory $outputDirectory
            $packageName = $case.Name
            $installerPath = Join-Path $outputDirectory "$packageName.exe"
            if (-not (Test-Path -LiteralPath $installerPath -PathType Leaf)) {
                throw "Installer was not created: $installerPath"
            }
            $versionInfo = (Get-Item -LiteralPath $installerPath).VersionInfo
            if ($versionInfo.FileVersion.Trim() -ne $case.FileVersion -or
                $versionInfo.ProductVersion.Trim() -ne $displayVersion -or $versionInfo.ProductName.Trim() -ne 'GITS') {
                throw 'The installer executable has incorrect Windows version metadata.'
            }
            $packageDirectory = Join-Path $outputDirectory '_CPack_Packages\INNOSETUP'
            $innoScript = Get-Content -LiteralPath (Join-Path $packageDirectory 'ISScript.iss') -Raw
            $directives = $innoScript -split '\r?\n'
            if ($directives -cnotcontains "DefaultDirName={%USERPROFILE}\GITS\$packageName" -or
                $directives -cnotcontains "AppId=GITS-Inno-$packageName" -or
                $directives -notcontains 'PrivilegesRequired=lowest' -or
                ($directives -match '^PrivilegesRequiredOverridesAllowed=')) {
                throw 'Setup must install only for the current user and default to the user profile.'
            }
            if (-not $innoScript.Contains('AppVersion=' + $displayVersion) -or
                -not $innoScript.Contains("AppVerName=GITS $displayVersion $architecture")) {
                throw 'The installer did not retain the full GITS version.'
            }
            if (-not $innoScript.Contains('innoInstaller.iss') -or
                -not $innoScript.Contains('Player\gitsPlayer.exe')) {
                throw 'The installer is missing its hooks or player payload.'
            }
            $packagePlayer = Join-Path $packageDirectory "$packageName\Player\gitsPlayer.exe"
            if ((Get-FileHash -LiteralPath $packagePlayer).Hash -ne $payloadHash) {
                throw 'CPack staging changed the player binary.'
            }
        }
        if (-not $innoHooks.Contains('Root: HKCU; Subkey: "Software\Classes\.gits"') -or
            -not $innoHooks.Contains('Root: HKCU; Subkey: "Software\Classes\.gits2"') -or
            -not $innoHooks.Contains('Root: HKCU; Subkey: "SOFTWARE\Khronos\Vulkan\ExplicitLayers"') -or
            -not $innoHooks.Contains('Tasks: registervulkanlayer')) {
            throw 'The installer is missing an association or Vulkan registration task.'
        }
        $env:GITS_TEST_VERSION = '3.0.999-dev+local.sha-abc1234'
        $env:GITS_TEST_ARCH = 'x64'
        & (Join-Path $PSScriptRoot 'makeInstaller.ps1') -Architecture x64 `
            -StageDirectory $installDirectory -OutputDirectory $outputDirectory
        $inferredInstaller = Join-Path $outputDirectory 'GITS_dev_3.0.999_x64.exe'
        if (-not (Test-Path -LiteralPath $inferredInstaller -PathType Leaf) -or
            (Get-Item -LiteralPath $inferredInstaller).VersionInfo.ProductVersion.Trim() -ne '3.0.999-dev+local.sha-abc1234') {
            throw 'The installer did not use the staged player version.'
        }
        $invalidLabelRejected = $false
        try {
            & (Join-Path $PSScriptRoot 'makeInstaller.ps1') -Architecture x64 `
                -StageDirectory $installDirectory -PackageLabel '..\outside' -OutputDirectory $outputDirectory
        } catch {
            $invalidLabelRejected = $_ -match 'Package label must be a filename stem'
        }
        if (-not $invalidLabelRejected) {
            throw 'A path was accepted as a package label.'
        }
        $env:GITS_TEST_VERSION = 'GITS_02.00.13.999'
        $env:GITS_TEST_ARCH = 'x64'
        $legacyVersionRejected = $false
        try {
            & (Join-Path $PSScriptRoot 'makeInstaller.ps1') -Architecture x64 `
                -StageDirectory $installDirectory -OutputDirectory $outputDirectory
        } catch {
            $legacyVersionRejected = $_ -match 'Could not determine the version and architecture'
        }
        if (-not $legacyVersionRejected) {
            throw 'The installer accepted a legacy GITS version string.'
        }
        if ((Get-FileHash -LiteralPath $payloadPath).Hash -ne $payloadHash) {
            throw 'Packaging changed the staged binary.'
        }
        if ($TestInstall) {
            $smokeStage = Join-Path $testRoot 'smoke-stage'
            $smokePlayer = Join-Path $smokeStage 'Player'
            $null = New-Item -ItemType Directory -Path $smokePlayer
            Copy-Item -LiteralPath $payloadPath -Destination $smokePlayer
            Copy-Item -LiteralPath $yamlPath -Destination (Join-Path $smokePlayer 'gits_config.yml')
            $env:GITS_PACKAGE_DIRECTORY = $smokeStage
            $env:GITS_PACKAGE_NAME = "GITS_smoke_$([guid]::NewGuid().ToString('N'))"
            $smokeOutput = Join-Path $testRoot 'smoke-output'
            & cpack --config (Join-Path $PSScriptRoot 'CPackConfig.cmake') -B $smokeOutput
            if ($LASTEXITCODE -ne 0) {
                throw 'Could not build the non-elevated installation test.'
            }
            $smokeScript = Get-Content -LiteralPath (Join-Path $smokeOutput '_CPack_Packages\INNOSETUP\ISScript.iss') -Raw
            if ($smokeScript -notmatch '(?m)^PrivilegesRequired=lowest\s*$') {
                throw 'The installation test is not configured for non-elevated execution.'
            }
            $smokeInstall = Join-Path $testRoot "installed user's GITS"
            $smokeInstaller = Join-Path $smokeOutput "$($env:GITS_PACKAGE_NAME).exe"
            $uninstaller = Join-Path $smokeInstall 'unins000.exe'
            foreach ($existingName in @('Uninstall.exe', 'unins000.exe', 'notes.txt', 'dump')) {
                $existingInstall = Join-Path $testRoot "existing-$existingName"
                $null = New-Item -ItemType Directory -Path $existingInstall
                $existingFile = Join-Path $existingInstall $existingName
                [System.IO.File]::WriteAllText($existingFile, 'existing installation')
                $process = Start-Process -FilePath $smokeInstaller -Wait -PassThru `
                    -ArgumentList '/VERYSILENT', '/SUPPRESSMSGBOXES', '/NORESTART', "/DIR=`"$existingInstall`""
                if ($process.ExitCode -eq 0 -or
                    [System.IO.File]::ReadAllText($existingFile) -ne 'existing installation' -or
                    (Test-Path -LiteralPath (Join-Path $existingInstall 'Player\gitsPlayer.exe'))) {
                    throw "The installer did not protect the directory containing $existingName."
                }
            }
            $savedDirectory = New-Item -ItemType Directory -Path (Join-Path $smokeInstall 'dump\nested')
            $savedConfig = Join-Path $savedDirectory.FullName 'gits_config.yml'
            Copy-Item -LiteralPath $yamlPath -Destination $savedConfig
            $savedHash = (Get-FileHash -LiteralPath $savedConfig).Hash
            try {
                $process = Start-Process -FilePath $smokeInstaller -Wait -PassThru `
                    -ArgumentList '/VERYSILENT', '/SUPPRESSMSGBOXES', '/NORESTART', "/DIR=`"$smokeInstall`""
                if ($process.ExitCode -ne 0) {
                    throw "The installation test failed with exit code $($process.ExitCode)."
                }
                $installedConfig = [System.IO.File]::ReadAllText((Join-Path $smokeInstall 'Player\gits_config.yml'))
                $expectedPath = $smokeInstall.Replace("'", "''")
                if (-not $installedConfig.Contains($expectedPath) -or $installedConfig.Contains('${Gits_install_dir}')) {
                    throw 'The installed config does not contain the chosen installation path.'
                }
            } finally {
                if (Test-Path -LiteralPath $uninstaller -PathType Leaf) {
                    $process = Start-Process -FilePath $uninstaller -Wait -PassThru `
                        -ArgumentList '/VERYSILENT', '/SUPPRESSMSGBOXES', '/NORESTART'
                    if ($process.ExitCode -ne 0) {
                        throw "The uninstallation test failed with exit code $($process.ExitCode)."
                    }
                    if (Test-Path -LiteralPath (Join-Path $smokeInstall 'Player\gitsPlayer.exe')) {
                        throw 'The uninstaller did not remove the installed player.'
                    }
                }
            }
            if ((Get-FileHash -LiteralPath $savedConfig).Hash -ne $savedHash) {
                throw 'Installation or uninstallation changed the dump folder.'
            }
        }
    }

    $dumpDirectory = New-Item -ItemType Directory -Path (Join-Path $installDirectory 'dump\nested')
    $dumpConfig = Join-Path $dumpDirectory.FullName 'gits_config.yml'
    Copy-Item -LiteralPath $yamlPath -Destination $dumpConfig
    $dumpHash = (Get-FileHash -LiteralPath $dumpConfig).Hash
    & (Join-Path $PSScriptRoot 'configureInstallation.ps1') -InstallDirectory $installDirectory
    if ((Get-FileHash -LiteralPath $dumpConfig).Hash -ne $dumpHash) {
        throw 'Configuration changed a file in the dump folder.'
    }
    $expectedYaml = "InstallationPath: '$($installDirectory.Replace("'", "''"))\Recorder'"
    $expectedText = 'path=' + $installDirectory.Replace('\', '\\') + '\Recorder'
    if ([System.IO.File]::ReadAllText($yamlPath) -ne $expectedYaml -or
        [System.IO.File]::ReadAllText($textPath) -ne $expectedText) {
        throw 'Installation paths were not substituted correctly.'
    }
    $yamlBytes = [System.IO.File]::ReadAllBytes($yamlPath)
    $textBytes = [System.IO.File]::ReadAllBytes($textPath)
    if ($yamlBytes[0] -ne 0xEF -or $yamlBytes[1] -ne 0xBB -or $yamlBytes[2] -ne 0xBF -or
        $textBytes[0] -eq 0xEF) {
        throw 'Configuration encoding was not preserved.'
    }

    $missingPlaceholderRejected = $false
    try {
        & (Join-Path $PSScriptRoot 'configureInstallation.ps1') -InstallDirectory $installDirectory
    } catch {
        $missingPlaceholderRejected = $true
    }
    if (-not $missingPlaceholderRejected) {
        throw 'A staging tree without placeholders was accepted.'
    }
    if ($BuildInstaller) {
        $invalidStageRejected = $false
        try {
            & (Join-Path $PSScriptRoot 'makeInstaller.ps1') -Architecture x64 `
                -StageDirectory $installDirectory -OutputDirectory $outputDirectory
        } catch {
            $invalidStageRejected = $true
        }
        if (-not $invalidStageRejected) {
            throw 'The packaging command accepted a staging tree without placeholders.'
        }
        $errorPath = Join-Path $testRoot 'packaging-error.txt'
        $scriptPath = Join-Path $PSScriptRoot 'makeInstaller.ps1'
        $process = Start-Process -FilePath 'powershell.exe' -NoNewWindow -Wait -PassThru `
            -ArgumentList '-NoProfile', '-File', "`"$scriptPath`"", '-Architecture', 'x64', `
                '-StageDirectory', "`"$installDirectory`"" -RedirectStandardError $errorPath
        $errorText = Get-Content -LiteralPath $errorPath -Raw
        if ($process.ExitCode -eq 0 -or $errorText -notmatch 'staged player config') {
            throw 'The packaging command failed before validating the staging directory.'
        }
    }
    Write-Output 'Installation configuration tests passed.'
} finally {
    if (Test-Path -LiteralPath $testRoot) {
        Remove-Item -LiteralPath $testRoot -Recurse -Force
    }
}