---
icon: octicons/cpu-24
title: Overview
---

# Overview

This page covers the **Level Zero backend**, which is work in progress and available on
Windows x64. GITS intercepts the Level Zero calls of an application, forwards them to the real
Level Zero loader and records them into a stream. `gitsPlayer` replays such a stream and can
write a trace of its commands. See [Replaying a stream](#replaying-a-stream).

!!! note "Streams of the removed Level Zero backend"
    Streams recorded with the older Level Zero backend, which has been removed, can only be
    replayed with an older GITS release.

# Recording an application

The interceptor is a drop-in replacement for the Level Zero loader, `ze_loader.dll`. Copy the
contents of `Recorder/FilesToCopyL0` into the directory of the executable; the bundled
`ze_loader.dll` is then loaded in place of the real one and forwards the calls of the
application to the loader that `Common.Recorder.LibL0` names, by default the `ze_loader.dll` of
the Windows system directory.

1. Copy the files of `Recorder/FilesToCopyL0` next to the executable.
2. Check that `Common.Recorder.InstallationPath` in the `gits_config.yml` next to the
   interceptor points to the `Recorder` directory of the installation.
3. Run the application.
4. Look at the log, `gits_<process id>.log`, which is written next to `gits_config.yml`.
5. When the application has exited, the stream, `stream.gits`, is in the directory that
   `Common.Recorder.DumpDirectoryPath` names.

With `Common.Recorder.Enabled` set to `false` no stream is recorded. The trace and the plugins
named in `Common.Recorder.Plugins` still get every call; if neither is enabled, the calls are
only forwarded to the real loader, which the log says. The `Benchmark` and `Statistics` plugins
read no arguments of the calls, so with only these enabled the recorder neither copies the
arguments nor keys the objects they name; with only `Statistics`, the calls get no keys either.
The log says which of these the enabled plugins do not need.

!!! note "What a stream holds"
    A stream holds the commands the application called, in the order of the calls, with their
    arguments and what they returned. A command that GITS cannot record with its arguments
    yet stops the recording with an error that names it, as the replay would run without it.
    With `Common.Recorder.Enabled` set to `false`, the trace and the plugins get such a command
    by its name only, and the log has the warning
    `Unsupported Level Zero command, given to the trace and the plugins by name only: <name>`
    for it, once per command.

## Host and shared memory

The host writes memory of `zeMemAllocHost` and `zeMemAllocShared` without a command. Before
each command through which a device may read or write such memory, the recorder compares the
pages the command reaches with what it last knew and records what changed, before the command.
For an immediate command list that is the append; for another command list it is
`zeCommandQueueExecuteCommandLists`, which runs everything the list reaches. A kernel reaches
the memory of its arguments, and all host or all shared memory when indirect access to it is
set (`zeKernelSetIndirectAccess`). Once the application waits for the commands that may write
the memory, the recorder takes what the device wrote as the new state, so the stream holds
only the bytes the host wrote and the replay keeps what its own device computes next to them.
Waiting for an append's event on a regular command list completes that append's writes, even
if the rest of the list is still running. A query of the status or the kernel timestamps of an
event that succeeded counts as such a wait, and the replay waits for the event before it. If
several commands may write the same allocation, the host must wait for all of those writers
before modifying it. Memory a kernel reaches only through indirect access or residency counts
as written by it too: what the host writes to such memory before the application waited for
the kernel is not recorded.

Memory gets other addresses in the replay. The player translates addresses in host and shared
memory updates, memory fill patterns and 8-byte kernel argument values. It replaces each aligned
8-byte word that points to a Level Zero allocation, module global or function
(`zeModuleGetFunctionPointer`) with its replay address. For a fill, alignment is relative to
the recorded destination address. `LevelZero.Player.TranslateStoredAddresses` set to
`false` writes them as recorded: use it only for data whose numbers look like such addresses.

## Sharing memory and semaphores with Vulkan

GITS records an application that imports Vulkan memory and semaphores into Level Zero by Windows
handles into one stream with the commands of both APIs: memory through
`ze_external_memory_import_win32_handle_t`, such as in `zeMemAllocDevice` or `zeImageCreate`,
semaphores through `zeDeviceImportExternalSemaphoreExt` with
`ze_external_semaphore_win32_ext_desc_t`. The other way, Vulkan imports the Windows handles of
memory and images that `zeMemGetAllocProperties` and `zeImageGetAllocPropertiesExt` export
through `ze_external_memory_export_win32_handle_t`.

- Copy the interceptor of Level Zero next to the executable as above, and record Vulkan with
  GITS from the start of the application as well, with the same `gits_config.yml`.
- The stream holds each handle as the key of the command that exported it; the trace shows it as
  `handle[export=<key>]` in Level Zero. The contents of imported memory come from the commands of
  the exporting API in the stream.
- Replay the stream with `gitsPlayer` as usual: the import gets the handle the replay of the
  export returned. The replay keeps a handle Level Zero exported until the memory is freed or the
  image destroyed.

## Where the recording stops

The recorder stops with an error rather than record a stream that replays differently:

- at `zeMemAllocShared` if the device supports concurrent host and kernel access, including
  atomic access, or the recorder cannot verify the capabilities because the call specifies
  no device or the device properties query fails;
- on a device whose kernels may access any memory of the host, such as that of `malloc`
  (`sharedSystemAllocCapabilities`);
- at an update of the mutable commands of a command list (zeCommandListUpdateMutableCommands*),
  or of the signal event of one, while the application holds host or shared memory, since the
  recorder could not tell which event ends the writes of the changed commands;
- where a command uses host memory the application did not allocate through Level Zero and the
  recorder cannot tell how many bytes of it;
- where `zeCommandQueueExecuteCommandLists` runs command lists that may write host or shared
  memory on a command queue whose creation the recorder did not see;
- where the driver refuses the marker the recorder adds to learn when commands that may write
  host or shared memory ended;
- at `zeMemAllocHost` with `ze_external_memmap_sysmem_ext_desc_t`, because the recorder cannot
  preserve the mapping between the imported allocation and the application's system buffer;
- at an import of memory or of a semaphore that succeeded with a Windows handle no recorded
  command exported, such as one Direct3D shared, or with an object the application named;
- at an import of memory or of a semaphore by a file descriptor
  (`ze_external_memory_import_fd_t`, `ze_external_semaphore_fd_ext_desc_t`), which is valid only
  in the recording process;
- at an export of a Windows handle of host or shared memory
  (`ze_external_memory_export_win32_handle_t` in `zeMemGetAllocProperties`), since a consumer in
  another API may read what the host wrote to it, which no Level Zero command carries into the
  stream. Export device memory instead;
- at a command that GITS cannot record with its arguments yet, which the replay would run
  without;
- at a function that the driver returns for `zeDriverGetExtensionFunctionAddress` or
  `zesDriverGetExtensionFunctionAddress` and GITS has no wrapper for, or that the real loader
  does not export, since the calls the application makes to it would be missing from the
  stream.

# Replaying a stream

`gitsPlayer` gives the commands of a stream to the Level Zero driver again and can write them
to a trace file:

``` bat
gitsPlayer.exe --Common.Shared.Trace.Enabled <stream directory>
```

- The player uses the `ze_loader.dll` of the Windows system directory and stops with an error
  if there is none. `Common.Player.LibL0` names another loader: a file name without a
  directory is taken from the Windows system directory, a path with a directory as it is.
- `Common.Player.Execute` set to `false` makes the player read the stream without calling a
  driver, which shows what a stream holds on a system without a Level Zero driver.
- An IPC handle of memory, of an event pool or of a counter-based event is replaced by the handle
  the replay got for the same object. The stream does not hold the memory or the events of
  another process, so the player stops with an error where the recording used successfully a
  handle that another process shared, and does not run a command that failed with one.
- A command that fails in the replay with a result other than the one it had when it was
  recorded is logged as an error, and the player logs a summary of them when it exits. If any
  failed and the stream was played to its end, the player exits with a failure.
- Plugins in `Plugins/LevelZero/`, named in `Common.Player.Plugins`, measure the CPU time
  between kernel launches (`Benchmark`) and count the commands (`Statistics`); see
  [Level Zero plugins](Plugins.md).
- A stream can be trimmed to a range of kernel launches; see
  [Level Zero subcapture](Subcapture.md).

## Trace

`Common.Shared.Trace.Enabled` switches the trace on. The player writes
`<stream directory name>_tracefile.txt` to the current directory or to the one that
`Common.Player.OutputTracePath` names. A replay traces what the driver returned, so the trace
of a replay with the driver the stream was recorded with is that of the recording.

```
6 T51136 zeKernelCreate(O4, [{stype=ZE_STRUCTURE_TYPE_KERNEL_DESC, pNext=nullptr, flags=0, pKernelName="add_constant"}], [O5]) = ZE_RESULT_SUCCESS
8 T51136 zeMemAllocHost(O3, [{stype=ZE_STRUCTURE_TYPE_HOST_MEM_ALLOC_DESC, pNext=nullptr, flags=0}], 16384, 64, 0x126d91fc000) = ZE_RESULT_SUCCESS
14 T51136 MemoryUpdateCommand(0x126d91fc000, [+0x0 data[count=4096]])
15 T51136 zeCommandListAppendLaunchKernel(O6, O5, [{groupCountX=1, groupCountY=1, groupCountZ=1}], O0, 0, nullptr) = ZE_RESULT_SUCCESS
```

A line starts with the position of the command in the stream and the thread that called it.
A handle is shown by its key (`O5`), which is the same wherever the stream names that object;
`O0` is a null handle. Enumerants, flags and results are shown by their names. A structure is
shown member by member, and the structures chained to it through `pNext` after it. A
`MemoryUpdateCommand` holds what the host wrote to host or shared memory at an address, by
offset and size. A command that is in the stream by its name only is shown by its name without
arguments. Submissions to a queue or immediate command list can block in synchronous and
default modes. Only synchronous mode guarantees that device work has ended on return.
`BlockingCallReturnedCommand(<position>)` marks where the call at that position returned.
The player runs the call on a worker thread and waits for it at the marker, so other threads'
commands, such as a host signal the work depends on, can run in between.

The recorder writes the same trace of the calls of an application, in the same format, if
`Common.Shared.Trace.Enabled` is set in the `gits_config.yml` it reads, also with
`Common.Recorder.Enabled` set to `false`. The file is named after the application.

# Troubleshooting

| Symptom | Cause |
|---------|-------|
| No log is written | The calls do not reach GITS: the files of `Recorder/FilesToCopyL0` are not in the directory of the executable, or the application loads the Level Zero loader by a full path. |
| A log, but no `stream.gits` | `Common.Recorder.Enabled` is `false`, or the recorder stopped with an error, which the log has; see [Where the recording stops](#where-the-recording-stops). |
| `Unsupported Level Zero command, given to the trace and the plugins by name only: <name>` | `Common.Recorder.Enabled` is `false`, and GITS cannot capture that command with its arguments yet. With it enabled, the recording stops with an error instead. |
| Commands fail in the replay with other results than in the recording, and the player exits with a failure | The driver or the device of the replay differs. The log lists the commands. |
| A plugin is not used | Its name in `Common.Recorder.Plugins` or `Common.Player.Plugins` is not the name of its folder under `Plugins/LevelZero/`, in any case, or the folder lacks `plugin.dll` or `config.yml`. The log has `PluginService - Loaded '<name>' plugin` for each plugin it loads, and a warning for each name it finds no Level Zero plugin for. |
