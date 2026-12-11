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

!!! note "Host and shared memory of cl_intel_unified_shared_memory"
    The application writes such memory without a command, so the recorder compares it with
    what it last knew before each command that uses it. With
    `OpenCL.Recorder.UsmHostWritesOnly` (the default) the stream holds only the bytes the host
    wrote: the recorder copies the memory a device wrote once it learns that the commands
    ended, so the replay keeps what its own device computes. The copies take memory: the
    recording stops with an error if they would take more than half the memory of the system,
    and on a device that lets the host write the memory while a kernel uses it. Record such
    applications on a system with more memory. Set to `false`, the option records each page of
    4096 bytes the host wrote whole, with what a device wrote to it; the replay then writes the
    recorded values over the results of its own commands, which can hide them.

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
  the lists the application got; the player warns about a platform or device the replay does
  not find, and the commands that use it fail. To replay on another platform or device, select
  it:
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
- Shared virtual memory is allocated at other addresses in the replay. Before the player
  writes data of the stream to such memory, it replaces each 8-byte aligned word that is an
  address in shared virtual memory of the stream by the address in the replay, so that
  kernels that follow addresses stored in memory find their data. A number with the bytes of
  such an address is replaced too. `OpenCL.Player.TranslateStoredSvmAddresses` set to
  `false` writes the data as recorded: use it only for data whose numbers look like such
  addresses, because kernels that follow stored addresses then read wrong memory.
- `Common.Shared.Trace.Enabled` switches the trace on. The file,
  `<stream directory name>_tracefile.txt`, is written to the current directory or to the one
  that `Common.Player.OutputTracePath` names. A replay traces what the driver returned, so the
  trace of a replay with the driver the stream was recorded with is that of the recording.

```
23 T4660 clCreateContext([0x1084, O1, 0x0], 1, [O3], 0x7ff640cf0f80, 0x0, [0]) = O4
24 T4660 UnsupportedCommand("clCreateImage")
31 T4660 BlockingCallReturnedCommand(27)
```

A line starts with the position of the command in the stream and the thread that called it.
An object is shown by its key (`O4`), which is the same wherever the stream names that
object; `O0` is a null handle. Enumerants and error codes are shown as numbers. A command
that is in the stream by its name only is shown as `UnsupportedCommand`. A read, write, copy
or map the application called blocking, and a `clFinish`, is in the stream where it was
called, and a `BlockingCallReturnedCommand` with its position where the call returned, after
what other threads did while it waited; the replay waits for the command, or for the commands
the queue got before the `clFinish`, there.

The recorder writes the same trace of the calls of an application, in the same format, if
`Common.Shared.Trace.Enabled` is set in the `gits_config.yml` it reads. The file is named
after the application and written to the current directory of the application, or to the
directory that `Common.Player.OutputTracePath` names.
