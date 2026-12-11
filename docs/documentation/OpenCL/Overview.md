---
icon: octicons/cpu-24
title: Overview
---

# Overview

This page covers the **OpenCL backend**, which is work in progress and available on Windows x64.
So far GITS intercepts the OpenCL calls of an application, forwards them to the real OpenCL
library and records them into a stream. `gitsPlayer` replays such a stream and writes a trace
of its commands. See [Replaying a stream](#replaying-a-stream).

!!! note "Streams of the removed OpenCL backend"
    Streams recorded with the older OpenCL backend, which has been removed, can only be replayed
    with an older GITS release.

# Recording an application

## Method 1: OpenCL layer

GITS provides a layer for the Khronos OpenCL ICD loader, the `OpenCL.dll` of the system. The
layer is the library `ClLayer_opencl_GITS_recorder.dll`, installed under `Recorder/OpenCLLayer`,
and reports the name `CL_LAYER_INTEL_opencl_GITS_recorder`. The application keeps using the
`OpenCL.dll` it uses without GITS, and the layer can be used together with other OpenCL layers.

The layer does nothing until the ICD loader is told to load it. Set the environment variable
`OPENCL_LAYERS` to the full path of the library before the application starts:

``` bat
set OPENCL_LAYERS=<install>\Recorder\OpenCLLayer\ClLayer_opencl_GITS_recorder.dll
```

Several layers are separated by semicolons.

!!! note "What the layer needs from the ICD loader"
    - The `OpenCL.dll` in use has to support layers. The layer is known to work with versions
      3.0.7 and 3.1.0 of the Khronos ICD loader. A loader that does not know layers ignores the
      variable, and nothing is intercepted.
    - The ICD loader ignores `OPENCL_LAYERS` in a process that runs elevated (as administrator).
    - The loader reads the variable once, on the first OpenCL call of the process.

!!! note "Installing GITS does not register the layer"
    The ICD loader also loads the layers listed in the Windows registry, under
    `HKEY_LOCAL_MACHINE\SOFTWARE\Khronos\OpenCL\Layers`: every `DWORD` value of that key names
    a layer library by its full path. The data of the value does not switch the layer on or
    off; the loader only orders the layers by it. A layer listed there is loaded into
    **every** application that uses OpenCL, and into elevated processes too; there is no switch
    to enable it for one application only. GITS therefore does not register the layer:
    installing GITS adds no value to that key, and `OPENCL_LAYERS` is the way to enable the
    layer.

## Method 2: Copy the interceptor DLL

The interceptor is a drop-in replacement for the system `OpenCL.dll`. Copy the contents of
`Recorder/FilesToCopyOCL` into the directory of the executable; the bundled `OpenCL.dll` is then
loaded in place of the real one and forwards the calls of the application to the `OpenCL.dll` of
the Windows system directory.

Use this method when the ICD loader does not support layers.

!!! warning "Use the layer or the interceptor"
    Enable only one of them for an application. If both are present in a process, GITS still
    handles each call once: it uses the real OpenCL functions of whichever comes first and
    logs a warning about the other.

## Steps

1. Enable interception with **one** of the methods above.
2. Check that `Common.Recorder.InstallationPath` in the `gits_config.yml` next to the layer or
   the interceptor points to the `Recorder` directory of the installation. GITS reads the file
   from the directory of the library in use, or from the directory named by the environment
   variable `GITS_CONFIG_DIR` if that is set.
3. Run the application.
4. Look at the log, `gits_<process id>.log`, which is written next to `gits_config.yml`. It
   says whether the calls reach GITS through the layer or through the interceptor. With
   `Common.Shared.LogLevel` set to `TRACE` it also has a line for every intercepted call.
5. When the application has exited, the stream, `stream.gits`, is in the directory that
   `Common.Recorder.DumpDirectoryPath` names. No stream is recorded if
   `Common.Recorder.Enabled` is `false`.

!!! note "What a stream holds"
    A stream holds the commands the application called, in the order of the calls, with their
    arguments and what they returned. A command that GITS cannot record with its arguments
    yet is in the stream by its name only, and the log has the warning
    `Unsupported OpenCL command, recorded by name only and not replayed: <name>` for it, once
    per command.

Extension functions that GITS does not know are passed to the application unmodified; GITS
does not see calls to them and names each one in a warning.

Memory that kernels use by its address, shared virtual memory and unified shared memory, is
described [below](#shared-virtual-memory-and-unified-shared-memory).

# Replaying a stream

`gitsPlayer` gives the commands of a stream to the OpenCL driver again and can write them to a
trace file, a line for each command with its arguments and what it returned:

``` bat
gitsPlayer.exe --Common.Shared.Trace.Enabled <stream directory>
gitsPlayer.exe --Common.Player.Execute.Value=0 --Common.Shared.Trace.Enabled <stream directory>
```

- The player uses the `OpenCL.dll` of the Windows system directory, the Khronos ICD loader,
  and stops with an error if there is none. `Common.Player.LibCL` names another library: a
  file name without a directory is taken from the Windows system directory, a path with a
  directory as it is.
- The platforms and devices of the stream are those the replay finds in the same places of
  the lists the application got. A platform in a place the replay lacks is the first
  platform of the replay with a GPU device, as the legacy OpenCL player chose, or the last
  platform if none has one, with a warning. The player warns about a device the replay does
  not find, and the commands that use it fail. On Windows the order of the platforms depends
  on the executable, so the same place may hold another GPU in the player than in the
  application; the player warns if the name of a platform or device that the stream holds
  differs in the replay. In streams that share objects with OpenGL or Vulkan, the OpenCL
  device must be the one the other API replays on; use `OpenCL.Player.PlatformOverride` and
  `OpenCL.Player.DeviceOverride` if it differs, which the warning about the device name
  shows when the stream holds it. To replay on another platform or device, select it:
    - `OpenCL.Player.PlatformOverride`: with `Enabled`, every platform of the stream is the
      platform at `Index` among those whose `CL_PLATFORM_VENDOR` contains `Vendor`, in any
      case, or among all platforms if `Vendor` is empty.
    - `OpenCL.Player.DeviceOverride`: with `Enabled`, every device that `clGetDeviceIDs`
      returned in the stream is the device at `Index` among all devices of the platform it
      returned them for. The type of device the stream asked for still applies.

    The player logs the platforms or devices of the replay and the one it selected, and stops
    with an error that lists them if there is no such platform or device.
- The player has none of the callbacks of the application. A command that was given one gets
  a function that does nothing, except `clBuildProgram`, which gets none, so that a program
  is built before the commands after the build use it.
- `Common.Player.Execute` set to `false` makes the player read the stream without calling a
  driver, which shows what a stream holds on a system without an OpenCL driver.
- A command that fails in the replay with an error code other than the one it had when it was
  recorded is logged as an error, and the player logs a summary of them when it exits. If any
  failed and the stream was played to its end, the player exits with a failure.
- Plugins in `Plugins/OpenCL/`, named in `Common.Player.Plugins`, measure the CPU time between
  kernel launches (`Benchmark`), change the options of program builds (`BuildOptions`),
  skip launches or change their work sizes (`LaunchOverride`), count the commands
  (`Statistics`) and hash the memory kernels used (`Dump`); see [OpenCL plugins](Plugins.md).
- Shared virtual memory and unified shared memory are allocated at other addresses in the
  replay, and the player translates the addresses stored in them (see
  [Addresses in memory](#addresses-in-memory)).
- `Common.Shared.Trace.Enabled` switches the trace on. The file,
  `<stream directory name>_tracefile.txt`, is written to the current directory or to the one
  that `Common.Player.OutputTracePath` names. A replay traces what the driver returned, so the
  trace of a replay with the driver the stream was recorded with is that of the recording.

```
23 T4660 clCreateContext([CL_CONTEXT_PLATFORM, O1, 0x0], 1, [O3], 0x7ff640cf0f80, 0x0, [CL_SUCCESS]) = O4
24 T4660 UnsupportedCommand("clCreateImage")
28 T4660 clGetImageInfo(O9, CL_IMAGE_FORMAT, 8, {order=CL_RGBA, type=CL_UNORM_INT8}, nullptr) = CL_SUCCESS
31 T4660 BlockingCallReturnedCommand(27)
```

A line starts with the position of the command in the stream and the thread that called it.
An object is shown by its key (`O4`), which is the same wherever the stream names that
object; `O0` is a null handle. Enumerants, flags (`CL_MEM_READ_ONLY|CL_MEM_COPY_HOST_PTR`) and
error codes (`CL_SUCCESS`) are shown by the names the OpenCL registry gives them. So are the
properties of a property list and those of their values that are enumerants or flags, the end
of a value that is a list (`CL_DEVICE_PARTITION_BY_COUNTS_LIST_END`), the members of image
formats and descriptors, and the values queries return where the specification gives their
type, such as `CL_DEVICE_TYPE` or `CL_IMAGE_FORMAT`; any other value is shown as a number, or
by its size for the bytes of a query. A command
that is in the stream by its name only is shown as `UnsupportedCommand`. A read, write, copy
or map the application called blocking, and a `clFinish`, is in the stream where it was
called, and a `BlockingCallReturnedCommand` with its position where the call returned, after
what other threads did while it waited; the replay waits for the command, or for the commands
the queue got before the `clFinish`, there.

The recorder writes the same trace of the calls of an application, in the same format, if
`Common.Shared.Trace.Enabled` is set in the `gits_config.yml` it reads. The file is named
after the application and written to the current directory of the application, or to the
directory that `Common.Player.OutputTracePath` names.

# Sharing with OpenGL

GITS records an application that shares OpenGL buffers, textures, renderbuffers and sync objects
with OpenCL through `cl_khr_gl_sharing` and `cl_khr_gl_event`, on Windows with WGL
(`CL_GL_CONTEXT_KHR` and `CL_WGL_HDC_KHR`), into one stream with the commands of both APIs.

- Copy the interceptors of both APIs next to the application executable: `OpenGL32.dll` from
  `Recorder/FilesToCopyOGL` and `OpenCL.dll` from `Recorder/FilesToCopyOCL`, together with one
  `gits_config.yml`. OpenGL has to be recorded from the start of the application.
- The stream holds the OpenGL objects that OpenCL commands take by the keys the OpenGL recorder
  gave them; the trace shows them as `GL:O<key>`. Their contents come from the OpenGL commands
  of the stream.
- Replay the stream with `gitsPlayer` as usual. The player replays both APIs and gives the OpenCL
  commands the OpenGL context and objects of the replay.

The recorder stops with an error at an OpenCL context whose OpenGL context it did not see
created, and at an OpenCL command that succeeded with an OpenGL object it did not see created:
the application was not recorded with the OpenGL interceptor from its start. Sharing through
EGL, GLX or CGL, and with Direct3D, DXVA or VA-API, is not recorded: the recorder stops at the
context.

# Sharing with Vulkan

GITS records an application that imports Vulkan memory into OpenCL buffers and images and shares
semaphores between Vulkan and OpenCL by opaque NT or KMT Windows handles
(`cl_khr_external_memory_win32`, `cl_khr_external_semaphore_win32`), into one stream with the
commands of both APIs.

- Copy the interceptors of both APIs next to the application executable: `vulkan-1.dll` from
  `Recorder/FilesToCopyVulkan` and `OpenCL.dll` from `Recorder/FilesToCopyOCL`, together with one
  `gits_config.yml`. Vulkan has to be recorded from the start of the application.
- The stream holds each handle as the key of the command that exported it; the trace shows it as
  `handle[export=<key>]`. The contents of shared memory come from the Vulkan commands of the
  stream.
- Replay the stream with `gitsPlayer` as usual, on the GPU it was recorded on: the application
  chose its Vulkan device by the UUID of its OpenCL device, which the stream holds as recorded.

The recorder stops with an error at an OpenCL command that succeeded with a handle no recorded
command exported, such as one Direct3D 12 shared, and at one that succeeded with a named handle,
a file descriptor or a Direct3D 12 fence.

# Shared virtual memory and unified shared memory

Kernels may use memory by its address: shared virtual memory (SVM) that `clSVMAlloc` allocates,
and the unified shared memory (USM) of the `cl_intel_unified_shared_memory` extension.

| Memory | How the application writes it | What the stream holds |
|--------|-------------------------------|-----------------------|
| Coarse-grained SVM | through maps and commands | the regions mapped for writing, at the unmap |
| Device USM (`clDeviceMemAllocINTEL`) | through commands only | the commands |
| Host and shared USM | without a command | what the host wrote, before each command |
| Fine-grained buffer SVM | without a command or a map | as for shared USM |
| Fine-grained system SVM | any memory of the host, without a command | not recorded: it stops |

The stream holds the allocations with the addresses the driver returned, and every address in
such memory as the address; the player passes the address at the same offset in the allocation
of the replay. What a device writes is not in the stream, because the device of the replay
writes it again. Host and shared USM and fine-grained SVM are filled with zeros when they are
allocated, in the recording and in the replay, so both start from the same contents.

## What the host wrote

The application writes host and shared USM and fine-grained SVM without a command. Before each
command that may read such memory, such as a kernel launch, a read, a write or a copy, the
recorder compares the pages of 4096 bytes the command reaches with what it last knew, and
records those that changed. A kernel reaches the memory of its arguments, the addresses listed
with `CL_KERNEL_EXEC_INFO_USM_PTRS_INTEL` or `CL_KERNEL_EXEC_INFO_SVM_PTRS`, and all host or all
shared memory when indirect access to it is set. Once the recorder learns that the commands that
use the memory ended, at `clFinish`, `clWaitForEvents`, a blocking command, a query of an event,
or an event callback of the application, it takes what a device wrote as the new state.

`OpenCL.Recorder.UsmHostWritesOnly`, on by default, makes the stream hold only the bytes the
host wrote: the recorder keeps a copy of the memory a device wrote at those points, so the
replay keeps what its own device computes next to them. The copies take time at those points,
about two to three times as long as comparing the memory alone, and memory: the recording stops
with an error if they would take more than half the physical memory. Record such applications on
a system with more memory. Set to `false`, the option records each page the host wrote whole,
with what a device wrote to it; the replay then writes the recorded values over the results of
its own commands, which can hide them.

The memory of a buffer or image created with `CL_MEM_USE_HOST_PTR`, which the recorder follows in
contexts whose devices all share memory with the host (see below), is recorded by whole pages
also with this option: kernels often write such memory whole, and copies of it would make each
wait take several times as long. The recorder compares it on all cores at each wait after a
command that may write it and before each command that uses it, which takes about 35 ms per GiB
each time on a system with a UHD 770, so an application that waits after each kernel that uses a
large buffer records more slowly than it runs.

## Addresses in memory

Memory gets other addresses in the replay, and the application may store addresses in memory.
Before the player writes data of the stream to SVM or USM, it replaces each 8-byte aligned word
that is an address in an allocation of the stream by the address in the replay, so that kernels
that follow addresses stored in memory find their data. It does the same with the value of a
kernel argument of 8 bytes or more that is not a memory object or a sampler, such as a struct
passed by value that holds a pointer to USM. A number with the bytes of such an address is
replaced too. `OpenCL.Player.TranslateStoredSvmAddresses` set to `false` writes the data and
passes the values of kernel arguments as recorded: use it only for data whose numbers look like
such addresses, because kernels that follow stored addresses then read wrong memory.

## Where the recording stops

The recorder stops with an error rather than record a stream that replays differently. With no
stream recorded (`Common.Recorder.Enabled` set to `false`), it logs a warning instead. It stops:

- where a command reads memory of the host that is device USM, which it cannot read;
- with `OpenCL.Recorder.UsmHostWritesOnly`, at an allocation of host or shared USM on a device
  that lets the host write it while a kernel uses it, and at a `clSVMAlloc` of fine-grained
  memory with `CL_MEM_SVM_ATOMICS`, because what the host writes while a kernel runs cannot be
  told from what the kernel writes. With the option set to `false` these get a warning, and
  what the host writes while kernels run is not recorded;
- with `OpenCL.Recorder.UsmHostWritesOnly`, where the copies would take more than half the
  physical memory, and where the recorder cannot copy shared memory that the driver moves back
  to the host because another thread keeps it busy;
- where the driver refuses a marker that the recorder enqueues to learn when a command that may
  write such memory ended;
- at a buffer or image created with `CL_MEM_USE_HOST_PTR` in host or shared USM or in
  fine-grained SVM, which commands and the host both write;
- at the first command that uses a buffer or image created with `CL_MEM_USE_HOST_PTR` in other
  memory of the host, in a context where only some devices share memory with the host, if the
  application wrote the memory without a command since it created the object: the replay of
  those writes would show them to all devices. In a context whose devices all share memory with
  the host, what the application writes is recorded as writes to the object before each command
  that uses it, unless the driver works on a copy of the memory, as for an image or for
  memory it cannot use in place; devices that do not share memory work on the copy made when
  the object was created, as the stream holds it;
- at the first command after such a write that uses an object created with
  `CL_MEM_USE_HOST_PTR` and `CL_MEM_HOST_READ_ONLY` or `CL_MEM_HOST_NO_ACCESS`, in a context whose
  devices all share memory with the host: the stream would replay the write as a write to the
  object, which the host may not write;
- on a device with fine-grained system SVM (`CL_DEVICE_SVM_FINE_GRAIN_SYSTEM`), where the
  application lets kernels use any memory of the host, or passes an address in no allocation of
  SVM or USM to a kernel or a command that takes such addresses.

## Comparing data with the Dump plugin

The `Dump` plugin writes a hash of the memory kernels used and of what the application read, in
the recording and in the replay, so the two can be compared; see [Dump](Plugins.md#dump). It reads
a kernel argument in USM, or in fine-grained SVM, and each address of
`CL_KERNEL_EXEC_INFO_USM_PTRS_INTEL` or, in fine-grained SVM, of `CL_KERNEL_EXEC_INFO_SVM_PTRS`,
as the whole allocation that holds it, and reads the region of a read into SVM or USM again after
the read. Coarse-grained SVM is not read, and a kernel that reaches memory only through the
indirect access flags reads nothing more. In the replay, the plugin gives the addresses it reads
back the addresses of the stream before it hashes them.

## Known limits

- A kernel that reaches memory only through an address stored in other memory, with neither the
  lists of `clSetKernelExecInfo` nor the indirect access flags naming it, may read data of the
  host older than the recording had: what the host wrote there is recorded before the next
  command that names the memory.
- What the host writes while kernels run, on devices with concurrent access or to fine-grained
  SVM with atomics, is not recorded.
- Fine-grained system SVM is not recorded.
- What the host writes to the memory of a buffer or image created with `CL_MEM_USE_HOST_PTR`
  without a command is recorded only in contexts whose devices all share memory with the host,
  and not while a command that writes the object runs.
- Numbers that look like addresses are translated too, and addresses stored in another form,
  such as offsets, are not.
- Streams recorded by earlier builds of this backend end where those builds stopped at memory
  they did not support yet, and a stream whose layout an earlier build wrote differently stops
  the replay with `The stream is damaged or was recorded by another version of GITS`. Record the
  application again.

# Troubleshooting

The recorder writes its log, `gits_<process id>.log`, next to the `gits_config.yml` it reads; the
player logs to the console. See [Plugins](Plugins.md) for the plugins named below.

| Symptom | Cause |
|---------|-------|
| No log is written | The calls do not reach GITS. With the layer, `OPENCL_LAYERS` does not name the full path of `ClLayer_opencl_GITS_recorder.dll`, the `OpenCL.dll` of the application is not an ICD loader that supports layers, or the process runs elevated (see [Method 1](#method-1-opencl-layer)). With the interceptor, the files of `Recorder/FilesToCopyOCL` are not in the directory of the executable. |
| A log, but no `stream.gits` | `Common.Recorder.Enabled` is `false`, or the recorder stopped with an error, which the log has; see [Where the recording stops](#where-the-recording-stops) and the sections on sharing with OpenGL and Vulkan. |
| `Unsupported OpenCL command, recorded by name only and not replayed: <name>` | The stream holds that command by its name only, and the replay does not run it, so what follows it in the replay may differ. |
| The player warns that it does not find a platform or a device of the stream, or that the stream was recorded on another platform or device, and commands fail | The system of the replay has other platforms or devices, or lists them in another order; select one with `OpenCL.Player.PlatformOverride` or `OpenCL.Player.DeviceOverride` (see [Replaying a stream](#replaying-a-stream)). |
| Commands fail in the replay with other error codes than in the recording, and the player exits with a failure | The driver or the device of the replay differs. The log lists the commands; a build that fails has its build log. Try another build option with `BuildOptions`, or another source with `DumpPrograms` and `OpenCL.Player.ProgramSubstitution`. |
| The replay computes other results | Record and replay with `Dump` (`Kernels: '+'`, `Reads: true`) and compare the files (see [Dump](Plugins.md#dump)); the first entry that differs names the launch or the read to look at. |
| The replay hangs | Skip ranges of launches with `LaunchOverride` to find the launch that hangs. |
| A plugin is not used | Its name in `Common.Recorder.Plugins` or `Common.Player.Plugins` is not the name of its folder under `Plugins/OpenCL/`, in any case, or the folder lacks `plugin.dll` or `config.yml`. The log has `PluginService - Loaded '<name>' plugin` for each plugin it loads. |
| `The stream is damaged or was recorded by another version of GITS` | The stream was written by another build of this backend; record the application again. A stream of the removed OpenCL backend replays only with an older GITS release. |
