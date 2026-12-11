---
icon: octicons/cpu-24
title: Plugins
---

OpenCL plugins extend capture and replay for the **OpenCL** backend. Built plugins install under `Plugins/OpenCL/`. For shared concepts (`config.yml`, environment overrides, interceptor-only runs), see [Plugins](../Plugins.md).

# Usage

Enable plugins under `Common.Recorder` or `Common.Player` using the `Plugins` list. Each entry must match the name returned by the library (`IPlugin::getName()`), which should match the `Info.Name` value in that plugin's `config.yml`. A plugin needs no stream: it also works with `Common.Recorder.Enabled` off.

``` yaml
Common:
  Recorder:
    Plugins: ['Benchmark'] # List of plugins to enable during capture
```

``` yaml
Common:
  Player:
    Plugins: [] # List of plugins to enable during playback
```

Example: enable `Benchmark` during OpenCL playback:

``` bat
gitsPlayer.exe --Common.Player.Plugins=[Benchmark] <stream directory>
```

## Configuration overrides

Scalar `Config:` keys can be overridden with `GITS_PLUGIN_*` environment variables, such as `GITS_PLUGIN_BENCHMARK_WARMUPLAUNCHES=0`. See [Environment overrides](../Plugins.md#environment-overrides) in the general plugins guide.

## Launch numbers

Plugins that select or count kernel launches number them alike: launch N is the N-th call of `clEnqueueNDRangeKernel` of any queue and any thread, failed ones included, so that a recording and its replay number the launches alike when one fails in only one of them. `clEnqueueTask` is not numbered. A range such as `1-7,14` selects launches; `-` selects none and `+` all.

# OpenCL plugins

| Name | Folder | Summary |
|------|--------|---------|
| `Benchmark` | `benchmark` | Writes the CPU time between kernel launches to a CSV file and logs the launch rate. Enabled by default during recording. |
| `Dump` | `dump` | Writes a hash of the contents of memory objects after kernel launches and of blocking reads, to compare a recording with its replay. |
| `Statistics` | `statistics` | Counts the OpenCL commands by name in a YAML report. |

## Benchmark

The **Benchmark** plugin measures CPU time, as the `Benchmark` plugins of DirectX 12, Vulkan and OpenGL do, and changes no command. Its unit is the kernel launch, numbered as in [Launch numbers](#launch-numbers): launch N is the N-th `clEnqueueNDRangeKernel` of the stream, whatever it returned; `clEnqueueTask` and `clEnqueueNativeKernel` are not counted. The time of a launch runs from the return of the enqueue before it to the return of its own enqueue, and that of launch 1 from the start of the first OpenCL command. An enqueue returns before its kernel runs, so the time is that of the application or the player between two launches, waits such as `clFinish` and blocking reads included. When threads of the application enqueue launches at the same time, the rows stay in the order of the stream and the time of a launch runs from the return of the launch before it in the stream; a launch that returned before that one has a time of 0. The launch rate then runs from the return of the last warm-up launch to the latest return of a launch after it. The player runs the launches one after another, in the order of the stream.

| Option | Default | Meaning |
|--------|---------|---------|
| `Output` | `benchmark.csv` | CSV file with the time of each launch: `Launch#,Time[sec]`. |
| `WarmupLaunches` | `3` | Number of initial launches excluded from the launch rate. |

The player writes the file into the working directory when it exits. The recorder writes it into `Common.Recorder.DumpDirectoryPath` when it has saved the stream, which is when the application exits or when a plugin closes the recorder earlier, as the `Benchmark` plugin of OpenGL does; the launches after the close are not in the stream and are not measured. With `Common.Recorder.Enabled` off, the recorder writes the file when it closes or the application exits. When OpenCL shares the process with OpenGL or Vulkan and the `Benchmark` plugin of that API writes its frame times to the same file, the launch times go to `Output` with `_OpenCL` before the extension, `benchmark_OpenCL.csv` by default; an OpenCL-only stream keeps `benchmark.csv`. The log names the file written. The log has the launches after the warm-up with their time and rate, and the number of commands with the time from the start of the first to the end of the last, which is the measure of a stream with few or no launches:

```
Benchmark: 17 launches in 0.0199819 s, 850.77 launches/s (excluding 3 warmup launches). Launch times written to benchmark.csv
Benchmark: 97 commands in 0.219048 s, from the start of the first to the end of the last
```

The times are taken in the plugin's layer, before and after the driver calls, so they include what the layers between them do; in the recorder, that is copying the outputs of the commands into the stream. With `Common.Player.Execute` off, they are the times of decoding the stream.

The plugin does not measure GPU time, as those of the other APIs do not: event profiling would need `CL_QUEUE_PROFILING_ENABLE` on the command queues and events the application did not ask for, which changes the replay.
