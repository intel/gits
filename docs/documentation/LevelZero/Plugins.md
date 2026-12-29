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
| `Dump` | `dump` | Writes a hash of the memory of the kernel arguments after launches and of what the application reads, to compare a recording with its replay. |
| `Statistics` | `statistics` | Counts the Level Zero commands by name in a YAML report. |

## Benchmark

The **Benchmark** plugin measures CPU time as the [OpenCL `Benchmark`](../OpenCL/Plugins.md#benchmark) does, and changes no command. A launch is a call of `zeCommandListAppendLaunchKernel`, `zeCommandListAppendLaunchKernelWithParameters`, `zeCommandListAppendLaunchCooperativeKernel`, `zeCommandListAppendLaunchKernelIndirect` or `zeCommandListAppendLaunchMultipleKernelsIndirect`, or, in a recorder that records no stream, of `zeCommandListAppendLaunchKernelWithArguments`, to an immediate command list or not, and launch N is the N-th of them in the stream, whatever it returned. The time of a launch runs from the return of the append before it to the return of its own append, and that of launch 1 from the start of the first Level Zero command. A regular command list runs only when it is executed, so the time of its launches is that of recording them; a command list executed more than once has its launches counted once.

| Option | Default | Meaning |
|--------|---------|---------|
| `Output` | `benchmark.csv` | CSV file with the time of each launch: `Launch#,Time[sec]`. |
| `WarmupLaunches` | `3` | Number of initial launches excluded from the launch rate. |

The player writes the file into the working directory when it exits; the recorder into `Common.Recorder.DumpDirectoryPath` when it has saved the stream or, with `Common.Recorder.Enabled` off, when it closes or the application exits. When OpenCL, or an API with frames, writes its benchmark to the same file in the process, the launches go to `benchmark_LevelZero.csv`, and those of OpenCL to `benchmark_OpenCL.csv`. The measurement ends when the recorder stops recording or the results are written, and a command that returns after that, also on another thread, counts neither in the file nor in the log. The log has the launches after the warm-up with their time and rate, and the number of commands with the time from the start of the first to the end of the last.

## Dump

The **Dump** plugin writes a hash of the contents of the memory of the kernel arguments after launches, so that the output of a recording and that of its replay can be compared, and changes no command of the application. For each argument of a selected launch that is an address in unified shared memory (USM) allocated through Level Zero, it reads the whole allocation and writes one line, and for each image argument all of the image:

```
- {Kind: Kernel, Key: 13, Launch: 1, Kernel: "fill", Arg: 0, Object: 0x000001f2a4c00000, Offset: 0, Type: DeviceUSM, Size: 16384, Hash: 0x6e513ec46ccb5874}
```

With `Reads`, it also writes what the copies of the application from USM or images to memory the host can see (host or shared USM, or memory not allocated through Level Zero) got, one line for each `zeCommandListAppendMemoryCopy`, `zeCommandListAppendMemoryCopyWithParameters`, `zeCommandListAppendMemoryCopyRegion`, `zeCommandListAppendImageCopyToMemory` or `zeCommandListAppendImageCopyToMemoryExt`:

```
- {Kind: Read, Key: 31, Command: zeCommandListAppendMemoryCopy, Object: 0x000001f2a4c00000, Offset: 0, Type: DeviceUSM, Size: 16384, Hash: 0x6e513ec46ccb5874}
```

An image entry names the image by its key in the stream, has `Type: Image`, and hashes its texels without padding:

```
- {Kind: Kernel, Key: 40, Launch: 2, Kernel: "blur", Arg: 0, Object: O12, Type: Image, Size: 65536, Hash: 0x2c43a130befc3b38}
```

For a buffer, `Object` and `Offset` name the source of the copy, which the plugin reads again after the copy, so it does not touch the destination. For a region, the hash is of its rows without the bytes between them. Reads of host or shared memory that the host does without a copy are not seen.

In a launch entry, `Key` is the key of the launch in the stream, `Object` the address of the allocation in the stream, `Offset` that of the argument in it, `Type` `DeviceUSM`, `HostUSM` or `SharedUSM`, and `Hash` the XXH3 of its bytes. Launch N is the N-th launch, failed ones included, as the [`Benchmark`](#benchmark) plugin numbers them; only those that succeeded are read. The recorder numbers launches as the application appends them, so launches that several threads append at the same time may have other numbers there than in the player. A launch of several kernels names each argument as `<kernel>.<argument>`. The player gives the words of the bytes that are addresses of its memory the addresses of the stream, unless `LevelZero.Player.TranslateStoredAddresses` is off.

The reads are appended to the command list of the launch or copy, between two barriers, and the entries are written once they completed. A regular command list reads again each time it is executed, with `zeCommandQueueExecuteCommandLists` or by an immediate command list, into the same host memory. Its entries have `Execution: <n>` after `Launch`, or after `Key` for a read, where n counts the executions of the list and of its clones since its first launch or its last reset:

```
- {Kind: Kernel, Key: 21, Launch: 5, Execution: 2, Kernel: "fill", Arg: 0, Object: 0x000001f2a4c00000, Offset: 0, Type: DeviceUSM, Size: 16384, Hash: 0x0f3a1c9b7d24e615}
```

The entries of an execution are written at the next command that finds its reads completed, at the latest before the next execution of the list. What is not read at all, such as a launch whose only arguments are images of formats that are not read, has one entry without `Execution`. So that the reads see the memory the launch left, a free of the memory, the reset or destruction of the list, the destruction of the context, a host wait for the event of the launch or copy and, in the player, the write of what the host wrote wait for them, for up to 5 seconds. A command of another command list that waits for the event of a launch or copy on the device may run before the reads do. On an out-of-order command list, the barriers make the commands after them wait for all commands before them.

An argument or a copy that is not read has an entry that says why:

| Entry | Meaning |
|-------|---------|
| `Skipped: MutableCommandList` | The launch was appended to a command list after the application got the identifier of one of its commands, which it may change later. |
| `Skipped: HostWaitedBeforeReads` | The host waited for the event of a launch or copy on an immediate command list, or found it signaled, before its reads were appended, as another thread can. It may have written the memory since. |
| `Skipped: RepeatedInSubmission` | One call executes the command list, or a clone of it, more than once. |
| `Skipped: GraphCapture` | The command list was capturing into a graph. |
| `Skipped: ImageFormat` | The image has a format without a fixed count of bytes in a pixel, such as a media format. |
| `Skipped: UnknownImage` | The plugin did not see the creation of the image. |
| `Skipped: OtherContext` | The source of the copy is memory of another context. |
| `Skipped: MemoryLimit` | The reads that did not complete and those of regular command lists hold `MaxPendingBytes`. |
| `Skipped: OutOfHostMemory` | The host memory to read into could not be allocated. |
| `Skipped: AmbiguousAddress` | The player found an address that is the end of one allocation and the start of another. |
| `Skipped: NotComplete`, `Skipped: NotCompleteAtExit` | The reads did not complete before their command list or context was destroyed, or before the exit. |
| `Error: <code>` | A call of the plugin failed with this result. |

Only the first mip level of an image is read. Memory a kernel reaches only through pointers in other memory (indirect access), memory not allocated through Level Zero and global variables of modules are not read, and neither are the launches of graphs.

A regular command list keeps the reads of the addresses and images its launches had. An application that frees such memory, or destroys such an image, and executes the list again, which is allowed only if the kernels no longer use the memory, makes the plugin read memory that was freed, and the device may fault.

| Option | Default | Meaning |
|--------|---------|---------|
| `Output` | `levelzero_dump.yml` | File of the entries. A relative path is in `Common.Recorder.DumpDirectoryPath` in the recorder and in the working directory in the player. |
| `Kernels` | `-` | Launches after which the memory of their arguments is read: `-` none, `+` all, or a range such as `1-7,14`. |
| `Reads` | `false` | Record what the copies of the application from USM or images to memory the host can see got. |
| `RawData` | `false` | Write the bytes to `<Output>.data/K<key>_A<argument>.bin`, and those of a read to `R<key>.bin`, as well, with `_E<execution>` before `.bin` on a regular command list. |
| `MaxPendingBytes` | `1073741824` | Most bytes the reads may hold: those that did not complete, and those of regular command lists until the list is reset or destroyed. An allocation that does not fit is skipped while others are held. |

Record with the plugin, then replay with it and compare the two files with `UtilityScripts/gits_opencl_dump_compare/compare_dumps.py`, which reads the entries of both backends:

``` bat
set GITS_PLUGIN_DUMP_KERNELS=+
gitsPlayer.exe --Common.Player.Plugins=[Dump] <stream directory>
python compare_dumps.py <recorder dump> <player dump>
```

## Statistics

The **Statistics** plugin counts the commands of the application in the recorder and those of the stream in the player, and changes no command. Commands that GITS does not support are counted by their name; the writes of the host to host or shared memory, which GITS saves in the stream, are not calls and are not counted.

| Option | Default | Meaning |
|--------|---------|---------|
| `Output` | `statistics.yml` | YAML report. A relative path is in `Common.Recorder.DumpDirectoryPath` in the recorder and in the working directory in the player. |

The report has the calls of each command under `ApiCalls.LevelZero` and the summary the plugins of all APIs share under `Statistics`; Level Zero adds no frames, so `FramesNum` is 0. The player writes the report when it exits; the recorder when it has saved the stream or, with `Common.Recorder.Enabled` off, when it closes or the application exits.
