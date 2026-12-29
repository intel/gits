---
icon: octicons/cpu-24
title: Plugins
---

Level Zero plugins extend capture and replay for the **Level Zero** backend. Built plugins install under `Plugins/LevelZero/`. For shared concepts (`config.yml`, environment overrides, interceptor-only runs), see [Plugins](../Plugins.md).

# Usage

Enable plugins under `Common.Recorder` or `Common.Player` using the `Plugins` list. GITS loads `Plugins/LevelZero/<folder>/plugin.dll` for each name in the list that is the name of a folder, ignoring case, and logs a warning for each name it finds no Level Zero plugin for. A plugin needs no stream: it also works with `Common.Recorder.Enabled` off.

``` bat
gitsPlayer.exe --Common.Player.Plugins=[Statistics] <stream directory>
```

# Level Zero plugins

| Name | Folder | Summary |
|------|--------|---------|
| `Benchmark` | `benchmark` | Writes the CPU time between kernel launches to a CSV file and logs the launch rate. Enabled by default during recording. |
| `Statistics` | `statistics` | Counts the Level Zero commands by name in a YAML report. |

## Benchmark

The **Benchmark** plugin measures CPU time as the [OpenCL `Benchmark`](../OpenCL/Plugins.md#benchmark) does, and changes no command. A launch is a call of `zeCommandListAppendLaunchKernel`, `zeCommandListAppendLaunchKernelWithParameters`, `zeCommandListAppendLaunchCooperativeKernel`, `zeCommandListAppendLaunchKernelIndirect` or `zeCommandListAppendLaunchMultipleKernelsIndirect`, or, in a recorder that records no stream, of `zeCommandListAppendLaunchKernelWithArguments`, to an immediate command list or not, and launch N is the N-th of them in the stream, whatever it returned. The time of a launch runs from the return of the append before it to the return of its own append, and that of launch 1 from the start of the first Level Zero command. A regular command list runs only when it is executed, so the time of its launches is that of recording them; a command list executed more than once has its launches counted once.

| Option | Default | Meaning |
|--------|---------|---------|
| `Output` | `benchmark.csv` | CSV file with the time of each launch: `Launch#,Time[sec]`. |
| `WarmupLaunches` | `3` | Number of initial launches excluded from the launch rate. |

The player writes the file into the working directory when it exits; the recorder into `Common.Recorder.DumpDirectoryPath` when it has saved the stream or, with `Common.Recorder.Enabled` off, when it closes or the application exits. When OpenCL, or an API with frames, writes its benchmark to the same file in the process, the launches go to `benchmark_LevelZero.csv`, and those of OpenCL to `benchmark_OpenCL.csv`. The measurement ends when the recorder stops recording or the results are written, and a command that returns after that, also on another thread, counts neither in the file nor in the log. The log has the launches after the warm-up with their time and rate, and the number of commands with the time from the start of the first to the end of the last.

## Statistics

The **Statistics** plugin counts the commands of the application in the recorder and those of the stream in the player, and changes no command. Commands that GITS does not support are counted by their name; the writes of the host to host or shared memory, which GITS saves in the stream, are not calls and are not counted.

| Option | Default | Meaning |
|--------|---------|---------|
| `Output` | `statistics.yml` | YAML report. A relative path is in `Common.Recorder.DumpDirectoryPath` in the recorder and in the working directory in the player. |

The report has the calls of each command under `ApiCalls.LevelZero` and the summary the plugins of all APIs share under `Statistics`; Level Zero adds no frames, so `FramesNum` is 0. The player writes the report when it exits; the recorder when it has saved the stream or, with `Common.Recorder.Enabled` off, when it closes or the application exits.
