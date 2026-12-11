---
icon: octicons/cpu-24
title: Overview
---

# Overview

This page covers the **OpenCL backend**, which is work in progress and available on Windows x64.
So far GITS intercepts the OpenCL calls of an application, forwards them to the real OpenCL
library and records them into a stream. `gitsPlayer` cannot replay such a stream yet.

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
