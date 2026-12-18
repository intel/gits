---
icon: simple/opengl
title: Plugins
---

OpenGL plugins extend capture and replay for the new **OpenGL** backend. Built plugins install under `Plugins/OpenGL/`. For shared concepts (`config.yml`, environment overrides, interceptor-only runs), see [Plugins](../Plugins.md).

# Usage

Enable plugins under `Common.Recorder` or `Common.Player` using the `Plugins` list. Each entry must match the name returned by the library (`IPlugin::getName()`), which should match the `Info.Name` value in that plugin’s `config.yml`.

``` yaml
Common:
  Recorder:
    Plugins: [] # List of plugins to enable during capture
```

``` yaml
Common:
  Player:
    Plugins: [] # List of plugins to enable during playback
```

Example: enable `Statistics` during OpenGL playback:

``` yaml
Common:
  Player:
    Plugins: ['Statistics']
```

## Plugin names

Use the **Name** column from the [summary table](#opengl-plugins). Full defaults and comments are in each plugin’s `config.yml` beside the plugin library.

## Configuration overrides

Scalar `Config:` keys can be overridden with `GITS_PLUGIN_*` environment variables. See [Environment overrides](../Plugins.md#environment-overrides) in the general plugins guide.

# OpenGL plugins

| Name | Folder | Summary |
|------|--------|---------|
| `Benchmark` | `benchmark` | Writes CPU swap-to-swap frame times to a CSV file and logs the average FPS. |
| `Statistics` | `statistics` | Aggregates OpenGL API call statistics to a YAML report. |

**Benchmark** measures CPU time between swaps. **Statistics** counts API usage. They are complementary, not interchangeable.

The recorder counts the swaps; the player counts the frames of the stream. In a stream with OpenGL and Vulkan, the `Benchmark` plugins of both count the frames of the stream, so a file they share, such as the default `benchmark.csv`, is written once, and a plugin that counted no frames does not replace it (see [OpenGL and Vulkan interop](../interop.md)).

**Statistics** counts the calls of each command, in total and per frame, in the recorder and in the player. A relative `Output` is in `Common.Recorder.DumpDirectoryPath` in the recorder and in the working directory in the player. The player writes the report when it exits. The recorder counts the commands it writes to the stream, including the meta-commands and the unsupported commands, and writes the report when it has saved the stream, so the report equals the player's report of that stream, unless another API recorded commands before the first OpenGL call. With `Common.Recorder.Enabled` off, the recorder counts the calls of the application, without meta-commands and unsupported commands, and writes the report when it closes or the application exits. Frames then end only at the OpenGL swaps, while a recorded stream's report, like the player's, also ends them at the frame ends of the other APIs of the stream. The totals are then exact, but with several rendering threads a call made while another thread swaps may be counted in the next frame.


