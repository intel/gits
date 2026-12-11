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
| `BuildOptions` | `buildOptions` | Removes, appends or replaces the options of `clBuildProgram`, `clCompileProgram` and `clLinkProgram` in the player. |
| `Dump` | `dump` | Writes a hash of the contents of memory objects after kernel launches and of what the application reads, to compare a recording with its replay, and optionally the images as image files. |
| `DumpPrograms` | `dumpPrograms` | Writes the sources, IL and binaries of the programs, with their build options, to files that `OpenCL.Player.ProgramSubstitution` can replace. |
| `LaunchOverride` | `launchOverride` | Skips kernel launches, or changes their work sizes, in the player. |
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

## BuildOptions

The **BuildOptions** plugin changes the options of program builds in the player, before the driver gets them, to try a compiler option on a stream or to find the option that breaks a build. The recorder gives the driver the options of the application, with a warning that the plugin does nothing there.

| Option | Default | Meaning |
|--------|---------|---------|
| `Remove` | `''` | Options removed from the recorded ones, separated by spaces. `-D NAME` and `-DNAME` are the same option; an option that ends with `*` removes every option that begins with the text before it, such as `-cl-std=*` or `-DFACTOR=*`. |
| `Append` | `''` | Options added after the recorded ones. |
| `Replace` | `false` | `Append` takes the place of the recorded options. |
| `Commands` | `'clBuildProgram clCompileProgram clLinkProgram'` | The commands whose options are changed. `clLinkProgram` takes linker options only. |

The `-I` options of the recording are never removed and stay in their order, also with `Replace`: the stream holds the headers of their directories, and the player gives the nth `-I` the directory to which it wrote the nth of them. An `-I` in `Append` is passed as it is.

Each change is logged with the command, its position in the stream and the options before and after it:

```
BuildOptions - clCompileProgram (command 10): options "-DFACTOR=3" replaced with "-DFACTOR=5 -cl-opt-disable"
```

A build that fails in the replay, but did not in the recording, is reported with the build log, as without the plugin. The stream is not changed, and a subcapture of the replay holds the recorded options.

## DumpPrograms

The **DumpPrograms** plugin writes a file for each program the recorder or the player creates, with the data the application gave the driver, and changes no command:

| Command | File |
|---------|------|
| `clCreateProgramWithSource` | `O<program>_<hash>.cl`, the strings joined |
| `clCreateProgramWithIL`, `clCreateProgramWithILKHR` | `O<program>_<hash>.spv` |
| `clCreateProgramWithBinary` | `O<program>_<index>_<hash>.bin`, a file for each device, `<index>` its place in the device list |

`<program>` is the key of the program in the stream and `<hash>` the 64-bit XXH3 hash of the file, as 16 hexadecimal digits, so that a recording and its replay name the files alike. Programs whose creation failed have no file. A binary that the application got with `clGetProgramInfo` from another program of the stream has a file in the recorder only: the player passes the binary that the replay built for that program, so it writes no file for it and substitutes none, and an edited file of that program also changes the binary.

| Option | Default | Meaning |
|--------|---------|---------|
| `OutputDir` | `opencl_programs` | Directory of the files. A relative path is in `Common.Recorder.DumpDirectoryPath` in the recorder and in the working directory in the player. |

The directory also has `programs.yml`, a list of the files and of the commands that build programs, in the order of the stream, with their options and, for `clCompileProgram`, the headers and, for `clLinkProgram`, the input programs:

```
- {Kind: Source, Program: O6, Key: 6, File: O6_efb647eca24c5098.cl}
- {Kind: Build, Program: O6, Key: 7, Command: clBuildProgram, Options: "-cl-std=CL2.0"}
```

The headers of the directories of `-I` options are not written: the stream holds them, and the player writes them to a temporary directory.

## Program substitution

`OpenCL.Player.ProgramSubstitution` makes the player create the programs from the files `DumpPrograms` wrote, edited or not, to try a change of a kernel on a stream. It is a player option, not a plugin, and is off by default:

``` bat
gitsPlayer.exe --OpenCL.Player.ProgramSubstitution.Enabled --OpenCL.Player.ProgramSubstitution.Directory=<directory of the files> <stream directory>
```

The player looks for the file of each `clCreateProgramWithSource`, `clCreateProgramWithIL`, `clCreateProgramWithILKHR` and `clCreateProgramWithBinary`, except for the binaries described in [DumpPrograms](#dumpprograms), in the directory under the name of the recording, and logs each file it uses and whether it was edited:

```
OpenCL.Player.ProgramSubstitution: clCreateProgramWithSource (command 6) creates O6 from <directory>\O6_efb647eca24c5098.cl, which was edited
```

The replay stops with an error if the directory or the file of a program is missing or the file is empty, and if creating, building or compiling a program from the files fails where it succeeded in the recording; a failed build is reported with its build log. The replay is not the one the stream describes, and a subcapture of the replay holds the programs of the stream.

## LaunchOverride

The **LaunchOverride** plugin skips kernel launches, or changes their work sizes, in the player, to find the launch that hangs or that writes what it should not, or to try other work-group sizes. Launches are numbered as [Launch numbers](#launch-numbers) says. The recorder gives the driver the launches of the application, with a warning that the plugin does nothing there.

| Option | Default | Meaning |
|--------|---------|---------|
| `SkipLaunches` | `'-'` | Launches the player skips: `-` none, `+` all, or a range such as `1-7,14`. |
| `WorkSizeLaunches` | `'-'` | Launches whose work sizes `GlobalWorkSize` and `LocalWorkSize` change, in the same form. |
| `GlobalWorkSize` | `''` | `''` keeps the recorded size; a size such as `64` applies to every dimension; sizes such as `256,4` apply to the dimensions in order, and the other dimensions keep their recorded sizes. |
| `LocalWorkSize` | `''` | As `GlobalWorkSize`; `null` lets the driver choose the local work size. |

A skipped launch is replaced with `clEnqueueMarkerWithWaitList` on its queue, with its wait list and its event, so the commands that wait for its event, or follow it in its queue, still run. The marker waits only for that wait list, so on an out-of-order queue it does not wait for the commands before it that the launch did not wait for. A launch selected by both ranges is skipped. Sizes after the dimensions of a launch are ignored; a launch whose recorded local work size is `NULL` keeps its work sizes, with a warning, if `LocalWorkSize` lists fewer sizes than it has dimensions. Work sizes the device does not accept make the launch fail in the replay, which is reported as a failure of the replay.

Each skipped or changed launch is logged with its number, its position in the stream and its kernel:

```
LaunchOverride - launch 3 (command 26, kernel triple) skipped: a marker takes its place
LaunchOverride - launch 4 (command 28, kernel triple): global work size 256 -> 128, local work size 32 -> null
```

The stream is not changed, and a subcapture of the replay holds the recorded launches. The `Dump` plugin still reads the arguments of a skipped launch where it selects it.


