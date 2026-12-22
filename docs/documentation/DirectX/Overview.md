---
icon: material/microsoft
title: Overview
---
# Features

**GITS** supports capture and replay of full DirectX12 workloads, including **D3D12** and supporting APIs such as **DXGI**, **DirectML**, and **DirectStorage**. Common features such as frame sub-capture, resource dumping, and screenshots are also supported.

## API Support

- Direct3D12
- DXGI
- DirectML
- [DirectStorage](DirectStorage.md)
- Intel XeSS
- Intel GPU Driver Extensions

## Plugins

Plugins can be used to extend the feature set of the **DirectX** backend during both capture and replay. See [Plugins](../Plugins.md) for shared configuration and the [DirectX plugin catalog](Plugins.md).

# Basic Usage

Using **GITS** is straightforward. Copy the API shims into the application directory, tweak the config file, and you are all set.

1. Copy the `FilesToCopyDirectX` into the directory with the executable you want to capture.
2. Update `gits_config.yml` to point to the right directories for `Common.Recorder.InstallationPath` and `DumpDirectoryPath`.
3. Run the application.
4. Exit the game normally.
5. A stream should be present under `Common.Recorder.DumpDirectoryPath`.
6. Rename `gitsPlayer.exe` to the desired executable name. This enables driver-side optimizations based on the executable name.
7. Run `gitsPlayer.exe PATH/TO/STREAM`.

Learn more about the configuration file options [here](../../configuration/DirectXAuto.md).

# Validation

The `Common.Shared.Validation` group enables the D3D12 debug layer. The player reads it from its
config file, and the recorder from the recorder config file, so validation can be enabled while
replaying and while recording.

```yaml
Common:
  Shared:
    Validation:
      Enabled: true
      GpuValidation: false
      Synchronization: true
      Severity: Error
      Log: true
```

```
gitsPlayer.exe --Common.Shared.Validation.Enabled path\to\stream
gitsPlayer.exe --Common.Shared.Validation.Enabled --Common.Shared.Validation.GpuValidation path\to\stream
```

| Option | D3D12 equivalent | Effect |
|--------|------------------|--------|
| `Enabled` | `ID3D12Debug::EnableDebugLayer` | Enables the debug layer |
| `GpuValidation` | `ID3D12Debug1::SetEnableGPUBasedValidation` | GPU-based validation (instruments shaders) |
| `Synchronization` | `ID3D12Debug1::SetEnableSynchronizedCommandQueueValidation` | Synchronized command queue validation |
| `Severity` | message severity | Minimum logged severity: `Verbose`, `Info`, `Warning` or `Error` |
| `Log` | - | Write messages to the GITS log (default `true`) |

The debug layer needs the `Graphics Tools` optional Windows feature (Settings -> System ->
Optional features). GITS stops with an error if `Enabled` is set and the debug layer is not
available. `Synchronization` is set by default. `GpuValidation` and `Synchronization` have no
effect without `Enabled`; GITS logs a warning when `GpuValidation` is set alone. In the player, the options have no effect when
`Common.Player.Execute` is disabled.

## Output

Every reported message is written to the GITS log (console and log file) at the level that
matches its severity: errors as `ERROR`, warnings as `WARNING`, info as `INFO` and verbose as
`TRACE`. When `Common.Shared.Trace.Enabled` is set, the message is also written to the trace file,
next to the API call that produced it. Set `Log: false` to write messages only to the trace
file, which can help when validation reports many of them. Each line has the form:

```
[DX12][<Severity>][<MessageId>] <text>
```

`<Severity>` is `E` (error), `W` (warning), `I` (info) or `V` (verbose).

`<MessageId>` is the numeric `D3D12_MESSAGE_ID`. Messages from the DXGI info queue use
`DXGI-<id>`, and NVIDIA raytracing validation messages use their NvAPI message code. D3D12
`CORRUPTION` messages count as `Error` and `MESSAGE` messages as `Verbose`.

Every occurrence of a message is reported. `Severity` is the only filter: info queue filters set by the application or by the stream do not
hide messages from GITS.

## Features tied to validation

`Enabled` also turns on:

- DRED breadcrumbs and page-fault reporting, written to a `_dred.txt` file when the device is
  removed;
- the `DXGI_CREATE_FACTORY_DEBUG` and `DML_CREATE_DEVICE_FLAG_DEBUG` flags;
- in the player, the DirectML debug runtime (`D3D12\DirectML.Debug.dll`) and debug information
  embedded in the shaders GITS compiles to patch GPU work;
- in the player, acceleration structure dumps (`DirectX.Features.RaytracingDump`), which require
  it.

The flags GITS adds are not written to recorded streams or to sub-captures: the recorded calls
carry the arguments the application or the source stream passed.

## Recording with validation

Set `Common.Shared.Validation.Enabled: true` in the recorder config file. With `GpuValidation`,
GITS logs a warning at startup: GPU-based validation slows the application down and can change
timing-dependent behavior in the capture. The recorder config file is shared by all APIs, so the
same setting stops Vulkan recordings, see the [Vulkan overview](../Vulkan/Overview.md#validation).

## Stream debug calls on replay

The stream's own `ID3D12Debug*` calls run on replay as recorded. A stream recorded from an
application that enables the debug layer therefore enables it on replay too, even when `Enabled`
is not set, but GITS reports no messages in that case. When `Enabled` is set, GITS applies
`GpuValidation` and `Synchronization` before each device is created, so they take precedence over
settings the stream made earlier.

The player skips the `SetBreakOnSeverity`, `SetBreakOnCategory` and `SetBreakOnID` calls of the
D3D12 and DXGI info queues, so a recorded break request does not stop replay at the first
matching message. The `DXGI_CREATE_FACTORY_DEBUG` and `DML_CREATE_DEVICE_FLAG_DEBUG` flags
recorded in the stream are used as recorded, so such streams need `Graphics Tools` or the
DirectML debug runtime. Sub-captures still contain these calls and flags as the source stream
has them.

## Changes from earlier versions

- `DirectX.Player.DebugLayer` and `DirectX.Recorder.DebugLayer` are replaced by
  `Common.Shared.Validation.Enabled`. Config files that still contain them load with a warning,
  but they no longer enable the debug layer.
- `Common.Shared.Trace.Print.DebugLayerWarnings` is removed; use `Severity`. Messages are now
  written to the log, not only to the trace file.
- Only errors are logged by default. Set `Severity: Warning` to also log warnings.
- Every occurrence of a message is logged; there is no limit on repeated messages.
- Synchronized command queue validation is on by default. Set `Synchronization: false` to turn
  it off.

# Sub-capture

Sub-capture is used to trim a stream. It is possible to generate a sub-capture of a single frame or even a single Command List. See [sub-capture section](Subcapture.md) for details.

# Application Specific Options

All application-specific configuration overrides can be found under `Overrides` in the configuration file.

The only expected compatibility option to toggle is `DirectX.Recorder.ShadowMemory`, which affects how mapped/unmapped resources are tracked and may impact the stability of certain applications. If there is a problem recording (or playing back) a stream for a given application, set `DirectX.Recorder.ShadowMemory` to `true` and try again.

