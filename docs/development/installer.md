---
icon: octicons/desktop-download-24
title: Installer
---

## Windows Installer

After building GITS, install [Inno Setup 7](https://jrsoftware.org/isdl.php).
The packaging script finds it in the default install location or on `PATH`.
It also requires CPack 3.27 or newer, included with [CMake](https://cmake.org/download/).
You can check the available version with `cpack --version`.

From the repository root, reconfigure the existing build to leave installation-path
placeholders, stage the files, and create the installer:

```powershell
cmake -S . -B build -DSKIP_INSTALL_PATH=ON
cmake --install build --config Release --prefix build/installer-dist
.\Scripts\Installer\makeInstaller.ps1 -Architecture x64 -StageDirectory build/installer-dist
```

Replace `build` and `Release` with the directory and configuration you built. For an
x86 build, use `-Architecture x86`. Staging skips Vulkan layer registration and its
configs are not usable until installed. If signing is required, sign the staged
binaries before running the packaging script.

The installer is written to `Scripts/Installer/Output` as
`<label>_<architecture>.exe`. An explicit `-PackageLabel` always takes precedence.
For example, `-PackageLabel Nightly_456 -Architecture x64` produces `Nightly_456_x64.exe`.
Supply the label without the architecture or extension. Without a label, development
builds use `GITS_dev_3.0.999_x64.exe` and releases use `GITS_3.0.12_x64.exe`, for example.
The full version always comes from the staged player, which must run on the packaging
machine. Packaging uses solid LZMA2 compression with eight block threads.

Run the resulting `.exe` to install GITS for the current user without administrator
privileges. Setup displays the full version and architecture. File associations and
Start menu shortcuts apply only to the current user.

Setup defaults to `%USERPROFILE%\GITS\<label>_<architecture>`, for example
`C:\Users\Alex\GITS\GITS_dev_3.0.999_x64`. You can choose another writable directory.

Setup creates Start menu shortcuts for **GITS Studio** and **GITS Launcher** when
their executables are included. The Start menu folder always uses the full version
and architecture, for example `GITS_3.1.12_x64`, regardless of the installation path.

Setup preserves the top-level `dump` folder
and all its contents during installation, replacement and uninstallation. Do not
include `dump` in the staging directory when building an installer.

If Setup recognizes a registered GITS installation at the selected path, it offers to
uninstall it first. Back up any changes to installed files before confirming.
Setup stops if removal fails or anything other than the `dump` folder remains.
Silent installs require a new directory or one empty except for `dump` up front.

When the manifest is present, Setup offers to register the Vulkan GITS recorder layer
for the current user. The Vulkan loader ignores this registration for elevated applications.
Register the layer from only one installation to avoid duplicate registrations.


## Linux Installer

There are currently no installer scripts for Linux available.
