---
icon: material/puzzle
title: Plugins
---

GITS supports **plugins** for both capture and replay on DirectX 12, Vulkan, OpenGL, OpenCL and Level Zero. Plugins are dynamic libraries loaded at runtime by `gitsPlayer.exe` or `gitsRecorder.dll`. Each plugin implements `IPlugin` defined in `plugins/IPlugin.h` and exposes a layer or service hooked into the recorder or player.

Built plugins install under an API-specific tree:

| API | Install directory |
|-----|-------------------|
| DirectX 12 | `Plugins/DirectX/` |
| Vulkan | `Plugins/Vulkan/` |
| OpenGL | `Plugins/OpenGL/` |
| OpenCL | `Plugins/OpenCL/` |
| Level Zero | `Plugins/LevelZero/` |

See the per-API catalogs for the full plugin list and API-specific enablement:

- [DirectX plugins](DirectX/Plugins.md)
- [Vulkan plugins](Vulkan/Plugins.md)
- [OpenGL plugins](OpenGL/Plugins.md)
- [OpenCL plugins](OpenCL/Plugins.md)
- [Level Zero plugins](#level-zero-plugins)

# On-disk layout

Each plugin folder contains:

- `plugin.dll` / `plugin.so`: Main library containing the plugin logic (Windows / Linux).
- `config.yml`: Configuration file (defaults, documentation, and `Info` metadata).
- `dependencies/`: Optional directory with extra libraries the plugin depends on.

# config.yml

Every plugin ships a `config.yml` beside `plugin.dll` / `plugin.so` with two top-level sections:

```yaml
Info:
  Name: 'HelloPlugin'       # Must match IPlugin::getName()
  Description: '...'

Config:
  SomeOption: true          # Plugin-specific keys
```

The **Name** in `Info` must match the string returned by `IPlugin::getName()` and the name you list in GITS configuration when enabling the plugin. Defaults and detailed comments live in each plugin’s `config.yml`.

At runtime, plugins load this file through `gits::LoadPluginConfig` defined in `plugins/common/pluginUtils.h`, which applies [environment overrides](#environment-overrides) before the plugin reads `Config` keys.

# Enabling plugins

DirectX 12, Vulkan, OpenGL, OpenCL and Level Zero share the same YAML keys:

| Recorder | Player |
|----------|--------|
| `Common.Recorder.Plugins` | `Common.Player.Plugins` |

Each list entry must match `IPlugin::getName()` / `Info.Name`. See [DirectX plugins](DirectX/Plugins.md#usage) and [Vulkan plugins](Vulkan/Plugins.md#usage) for examples.

> The older `DirectX.Player.Plugins` / `DirectX.Playback.Plugins` (Player) and `DirectX.Recorder.Plugins` / `DirectX.Capture.Plugins` (Recorder) paths are still accepted for backward compatibility, but are deprecated in favor of the `Common.*.Plugins` options above.

> `Common.Recorder.Plugins` defaults to `[Benchmark]`, so the [`Benchmark`](DirectX/Plugins.md#directx-plugins) plugin is enabled during recording out of the box. That includes the [OpenCL `Benchmark`](OpenCL/Plugins.md#benchmark), which measures the CPU time between kernel launches. Level Zero has no `Benchmark` plugin, so a Level Zero recording with the default logs a warning that it found none. Set `Common.Recorder.Plugins: []` (or list only the plugins you want) to disable it.

# Environment overrides

Plugin settings in each folder’s `config.yml` can be overridden with environment variables without editing the install tree. This applies to **DirectX, Vulkan, OpenGL, OpenCL and Level Zero** plugins the same way.

Variables use the form `GITS_PLUGIN_<PLUGIN>_<KEY>=<value>`:

| Piece | Rule | Example |
|-------|------|---------|
| Prefix | `GITS_PLUGIN_` | |
| Plugin | `Info.Name` / `IPlugin::getName()`, uppercased | `HelloPlugin` → `HELLOPLUGIN` |
| Key | YAML key under `Config`, uppercased | `PrintFrames` → `PRINTFRAMES` |

> Only **scalar keys directly under `Config:`** are overridden. Nested maps, sequences (for example hook lists), and other structures are not supported yet.

Only variables that match a key present in the loaded `config.yml` are read; other `GITS_PLUGIN_*` variables are ignored.

Example for **HelloPlugin** during DirectX playback:

```cmd
set GITS_PLUGIN_HELLOPLUGIN_PRINTFRAMES=false
set GITS_PLUGIN_HELLOPLUGIN_PRINTGPUSUBMISSIONS=false
gitsPlayer --Common.Player.Plugins="[HelloPlugin]" path\to\stream.gits
```

Example for **HelloPlugin** during Vulkan playback:

```cmd
set GITS_PLUGIN_HELLOPLUGIN_PRINTQUEUESUBMITS=false
gitsPlayer --Common.Player.Plugins="[HelloPlugin]" path\to\stream.gits
```

When an override is applied, `gitsPlayer` logs the environment variable name and value at INFO level.

# Interceptor only

Plugins can run without recording a stream. Disable the recorder and load a plugin as usual:

``` yaml
Common:
  Recorder:
    Enabled: false
```

# Level Zero plugins

Level Zero plugins install under `Plugins/LevelZero/<folder>/`, where the folder has the name of the plugin; GITS loads only the plugins named in `Common.Recorder.Plugins` or `Common.Player.Plugins`, ignoring case. They work with or without a stream.

| Name | Folder | Summary |
|------|--------|---------|
| `Statistics` | `statistics` | Counts the Level Zero commands by name in a YAML report. |

The **Statistics** plugin counts the commands of the application in the recorder and those of the stream in the player, and changes no command. Commands that GITS does not support are counted by their name; the writes of the host to memory the device reads, which GITS saves in the stream, are not calls and are not counted. Its `Output` option (`statistics.yml`) is a YAML report in `Common.Recorder.DumpDirectoryPath` in the recorder and in the working directory in the player, with the calls of each command under `ApiCalls.LevelZero` and the summary the plugins of all APIs share under `Statistics`; Level Zero adds no frames, so `FramesNum` is 0. The player writes the report when it exits; the recorder when it has saved the stream or, with `Common.Recorder.Enabled` off, when it closes or the application exits.

``` bat
gitsPlayer.exe --Common.Player.Plugins=[Statistics] <stream directory>
```
