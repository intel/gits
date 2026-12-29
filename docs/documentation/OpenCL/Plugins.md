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

The player writes the file into the working directory when it exits. The recorder writes it into `Common.Recorder.DumpDirectoryPath` when it has saved the stream, which is when the application exits or when a plugin closes the recorder earlier, as the `Benchmark` plugin of OpenGL does; the launches after the close are not in the stream and are not measured. With `Common.Recorder.Enabled` off, the recorder writes the file when it closes or the application exits. When OpenCL shares the process with OpenGL or Vulkan and the `Benchmark` plugin of that API writes its frame times to the same file, the launch times go to `Output` with `_OpenCL` before the extension, `benchmark_OpenCL.csv` by default; an OpenCL-only stream keeps `benchmark.csv`. The same holds when the `Benchmark` plugin of Level Zero writes its launch times to the same file, which then go to `benchmark_LevelZero.csv`. The log names the file written. The log has the launches after the warm-up with their time and rate, and the number of commands with the time from the start of the first to the end of the last, which is the measure of a stream with few or no launches:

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

## Dump

The **Dump** plugin writes a hash of the memory the application sees, in the recorder and in the player, so that a recording and its replay can be compared, and changes no command. The entries name the commands and the objects by their keys in the stream, which are the same in the recording and in the replay.

- **After kernel launches** (`Kernels`): after each selected launch that succeeded, each memory object that is an argument of the kernel, and the whole allocation of each argument or address in USM or in fine-grained SVM: the arguments of `clSetKernelArgMemPointerINTEL` and `clSetKernelArgSVMPointer`, and the addresses of `CL_KERNEL_EXEC_INFO_USM_PTRS_INTEL` and `CL_KERNEL_EXEC_INFO_SVM_PTRS`. Coarse-grained SVM is not read, and a kernel that reaches memory only through the indirect access flags reads nothing more.
- **What the application reads** (`Reads`): each read of a buffer or an image (`clEnqueueReadBuffer`, `clEnqueueReadBufferRect`, `clEnqueueReadImage`) and each map for reading (`CL_MAP_READ`) of a buffer, an image or SVM (`clEnqueueMapBuffer`, `clEnqueueMapImage`, `clEnqueueSVMMap`). A blocking read into host memory and a blocking map are hashed when they return. A read that does not block, or that fills SVM or USM, is read again by the plugin after it, the way kernel arguments are read. The region of a map that does not block is hashed once the map completed, which the plugin checks after each command and before the unmap.

The plugin does not block the application or the replay: it enqueues its reads after the command and writes the entries once they completed, which it checks after each command, so a launch that waits for the application, such as for a user event, still runs. In the recorder, also with `Common.Recorder.Enabled` off, it does not check for completed reads and maps in a callback of the application, where it cannot wait for the data; a later command outside callbacks writes their entries, or the exit does. An unmap, a free of memory it reads and a release of an object with host memory it reads still write entries in a callback, from the event status alone, which the plugin warns of once. Until written, the bytes of its reads count against `MaxPendingBytes`. The bytes of a read whose status query or wait failed are not freed, as the read may still write them, and count until the exit, so later reads may be skipped with `MemoryLimit`. In the player, the words that are addresses of SVM or USM of the replay are given the addresses of the stream before they are hashed, unless `OpenCL.Player.TranslateStoredSvmAddresses` is off. `clEnqueueTask` is not a launch and is not read.

| Option | Default | Meaning |
|--------|---------|---------|
| `Output` | `opencl_dump.yml` | File of the entries, one line of YAML each. A relative path is in `Common.Recorder.DumpDirectoryPath` in the recorder and in the working directory in the player. |
| `Kernels` | `'-'` | Launches after which the arguments are read: `-` none, `+` all, or a range such as `1-7,14`, numbered as in [Launch numbers](#launch-numbers). |
| `Reads` | `false` | Hash what the application reads. |
| `OmitReadOnly` | `false` | Leave out memory objects created with `CL_MEM_READ_ONLY`. |
| `RawData` | `false` | Also write the bytes of each entry to a file in the directory `<Output>.data`: `K<key>_A<argument>.bin` for an argument of a launch, `K<key>_E<index>.bin` or `K<key>_S<index>.bin` for an address of the USM or SVM list of `clSetKernelExecInfo`, and `R<key>.bin` for a read. |
| `Images` | `false` | Also write the images that are read to image files in `<Output>.data`, as described below. |
| `ImageFormat` | `'PNG'` | `PNG` or `JPEG`. |
| `MaxPendingBytes` | `1073741824` | The most bytes the reads that did not complete yet may hold, including those whose status query or wait failed. An object that does not fit is not read while any are held. With none held, an object is read whatever its size, so a single read can exceed this. |

A line is an entry of one of two kinds, with the hash of the bytes in `Hash`, the 64-bit XXH3 hash as `0x` and 16 hexadecimal digits:

```
- {Kind: Kernel, Key: 13, Launch: 1, Kernel: "fill", Arg: 0, Object: O8, Type: Buffer, Size: 16384, Hash: 0x6e513ec46ccb5874}
- {Kind: Read, Key: 19, Command: clEnqueueMapBuffer, Object: O8, Offset: 256, Size: 1024, Hash: 0xac9b0fcca57e8eab}
```

`Key` is the key of the launch or of the read, `Object` the key of the memory object or, for SVM and USM, the address of the allocation in the stream, with the `Offset` of the address in it. An entry that has no hash says why: `Error:` with the error code of a read that failed, or `Skipped:` with the reason it was not read:

| Reason | Meaning |
|--------|---------|
| `OutOfOrderNoEvent`, `OutOfOrderWaitList` | A launch or a read on an out-of-order queue that has no event or waits for events, after which the plugin cannot read in order. |
| `MemoryLimit`, `OutOfHostMemory` | The object did not fit in `MaxPendingBytes` or in the memory of the host. |
| `AmbiguousAddress` | In the player, a word of the memory may be either of two addresses of the stream. |
| `NotCompleteAtUnmap` | The application unmapped a map that does not block before the plugin saw it complete. |
| `NotCompleteAtExit` | The read did not complete within 5 seconds of the exit; the plugin logs an error. |

With `Images`, the 2D images, the layers of 2D image arrays and the slices of 3D images that the plugin reads, as arguments of launches or for reads, are also written to image files named as the resource dumps of Vulkan and DirectX 12 name theirs: `command_<key>_image_O<object>.png`, with `_array_<layer>` or `_slice_<slice>` before the extension. As in Vulkan, the texels are written as 8-bit RGB, normalized and floating-point channels scaled to 0-255; formats of integers have no image file, which the plugin logs once per format, and `RawData` writes their bytes.

When a plugin closes the recorder before the application exits, the launches and reads after the close are not dumped, as they are not in the stream. Compare the files of the recording and the replay entry by entry; the first entry that differs names the launch or the read to look at.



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

## Statistics

The **Statistics** plugin counts the OpenCL commands by name, as the `Statistics` plugins of the other APIs count theirs, and changes no command: the commands of the application in the recorder, and those of the stream in the player.

| Option | Default | Meaning |
|--------|---------|---------|
| `Output` | `statistics.yml` | YAML report. A relative path is in `Common.Recorder.DumpDirectoryPath` in the recorder and in the working directory in the player. |

The report has the number of calls of each command under `ApiCalls`, and a summary under `Statistics` that the plugins of all APIs share: `ApiFunctionsNum` is the number of different commands and `CallsNum` the number of calls. `FramesNum` and `AvgAppCallsNumPerFrame` describe the frames of OpenGL, Vulkan or DirectX 12: OpenCL adds no frames, so for a stream with OpenCL only `FramesNum` is 0. When OpenCL shares the process with another API whose `Statistics` plugin writes to the same file, the file has the commands of each API under `ApiCalls` and the summary of all of them.

```
Statistics:
  ApiFunctionsNum: 3
  FramesNum: 0
  CallsNum: 7
  StateInitCallsNum: 0
  ApplicationCallsNum: 7
  AvgAppCallsNumPerFrame: 7
ApiCalls:
  OpenCL:
    - Name: clCreateBuffer
      Num: 2
```

The player writes the report when it exits. The recorder writes it when it has saved the stream, and counts the commands up to its close when a plugin closes it before the application exits, as the commands after the close are not in the stream. With `Common.Recorder.Enabled` off, the recorder writes it when it closes or the application exits. The log names the file: `Statistics printed into <file> file.`


