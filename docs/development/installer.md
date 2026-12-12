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

The installer is written to `Scripts/Installer/Output`. Its name and version come from
the staged player, which must run on the packaging machine.

Run the resulting `.exe` to install GITS; it requests administrator privileges for
system registration.

The installer registers the VulkanLegacy layer and offers to register the newer
Vulkan layer when their manifests are present. Uninstall an existing installation
before installing into the same directory. Uninstall older versions before registering
new Vulkan layers to avoid duplicate registrations for the same layer.


## Linux Installer

There are currently no installer scripts for Linux available.
