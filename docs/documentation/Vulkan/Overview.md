---
icon: simple/vulkan
title: Overview
---

# Overview

This page covers the **new Vulkan backend**. GITS records Vulkan API calls made
by an application into a stream and replays them with `gitsPlayer`. Common
features such as [frame sub-capture](Subcapture.md), [resource dumping](ResourceDumping.md), and
screenshots are supported.

!!! note "VulkanLegacy streams"
    The older VulkanLegacy backend has been removed. `gitsPlayer` stops with an error on streams
    recorded with it; replay them with an older GITS release that supports VulkanLegacy.

# Recording a stream

## Method 1: Vulkan layer (recommended, Windows and Linux)

GITS registers as a Khronos **explicit layer** named
`VK_LAYER_INTEL_vulkan_GITS_recorder` (installed under `Recorder/VulkanLayer`).
Because it is explicit, it records nothing until you enable it:

- **Windows:** the installer registers the layer for the current user by default.
  Elevated applications ignore per-user registration. For non-elevated apps, enabling it in **Vulkan
  Configurator** (set this layer's control to *Enable*) or setting
  `VK_INSTANCE_LAYERS=VK_LAYER_INTEL_vulkan_GITS_recorder` is enough. If you use a
  portable build that was not installed (so the layer isn't registered), also set
  `VK_LAYER_PATH=<install>/Recorder/VulkanLayer`, as on Linux.
- **Linux:** point the loader at the layer directory and enable it:

  ``` bash
  export VK_LAYER_PATH=<install>/Recorder/VulkanLayer
  export VK_INSTANCE_LAYERS=VK_LAYER_INTEL_vulkan_GITS_recorder
  ```

!!! note
    The **Vulkan Configurator** GUI (`vkconfig`) is part of the [LunarG Vulkan SDK](https://vulkan.lunarg.com/), so enabling the layer that way requires the SDK to be installed. The `VK_INSTANCE_LAYERS` (and, on Linux, `VK_LAYER_PATH`) environment-variable method needs only the Vulkan loader/runtime that ships with the GPU driver and does **not** require the SDK.

The layer works even when replacing the loader DLL is not feasible, and it can
coexist with other layers (for example validation).

!!! note "Instance-level suppression caveat"
    `Vulkan.Shared.SuppressExtensions` and `Vulkan.Recorder.SuppressLayers` are **not** applied to *instance*-level extensions and layers in layer mode. The Vulkan loader answers the pre-instance queries (`vkEnumerateInstanceExtensionProperties` / `vkEnumerateInstanceLayerProperties`) itself and does not route them through an explicit layer, so GITS cannot hide them during capture this way. Instance-level entries are instead filtered at **replay** time via `Vulkan.Player.SuppressLayers` (independent from the recorder-side list, so a layer that must stay loaded while capturing to avoid crashing the app can still be dropped on replay, or vice versa); capturing through the [interceptor](#method-2-copy-the-interceptor-dll-windows) additionally suppresses `Vulkan.Recorder.SuppressLayers` entries during capture. Device-level extension suppression and `SuppressPhysicalDeviceFeatures` work in both layer and interceptor modes.

## Method 2: Copy the interceptor DLL (Windows)

The interceptor is a drop-in replacement for the system Vulkan loader
(`vulkan-1.dll`). Copy the contents of `FilesToCopyVulkan` into the directory of
the executable you want to capture; the bundled `vulkan-1.dll` is then loaded in
place of the real loader and records the application's calls.

## Steps

1. Enable interception with **one** of the methods above.
2. Update `gits_config.yml` to point to the right directories for
   `Common.Recorder.InstallationPath` and `Common.Recorder.DumpDirectoryPath`.
3. Run the application.
4. Exit the application normally.
5. A stream should be present under `Common.Recorder.DumpDirectoryPath`.
6. Rename `gitsPlayer.exe` to the desired executable name. This enables
   driver-side optimizations based on the executable name.
7. Play it back with `gitsPlayer.exe PATH/TO/STREAM`.

Learn more about the configuration file options
[here](../../configuration/VulkanAuto.md).

With `Common.Recorder.Enabled` set to `false` and no trace, screenshots, HUD or plugin enabled,
the application calls the device-level functions of the driver directly, so GITS does not log
their failed `VkResult` values.

## Physical device feature suppression

`Vulkan.Shared.SuppressPhysicalDeviceFeatures` accepts a list of feature selectors. An
unqualified member name, such as `meshShader`, matches that member name in every recognized
feature structure, including NV and EXT variants, ignoring case. A qualified selector, such as
`VkPhysicalDeviceBufferDeviceAddressFeaturesKHR.bufferDeviceAddress`, matches that feature and
the equivalents explicitly linked by the Vulkan registry. Matching is case-insensitive and does
not use substring matching. Unknown or unsupported selectors produce a recording warning.

During recording, GITS suppresses matching core feature-query results and recognized structures
in the `vkGetPhysicalDeviceFeatures2` output chain. This does not change application device-create
requests; GITS warns if an application still enables a suppressed feature. During replay, GITS
suppresses matching enabled core and recognized `pNext` features at device creation, warning for
each enabled feature it disables. Replay continues, but may fail or behave incorrectly if the
stream requires a suppressed feature.

## Image memory requirements for portable recordings

The recorder can report larger image memory requirements to the application, allowing its
allocator to reserve extra space and adjust suballocation offsets for replay on hardware with
larger requirements. Configure this before recording, for example:

```yaml
Vulkan:
  Recorder:
    Portability:
      ImageMemoryRequirementIncrease:
        Size:
          Percent: 25
          FixedAmount: 65536
        Alignment: 65536
```

`FixedAmount` and `Alignment` are in bytes. The recorder adds the percentage
(rounded upward) and fixed amount to the image's reported size. Alignment constrains the binding
offset. A nonzero image alignment override must be a power of two, no smaller than the driver
requirement, and a multiple of it; otherwise a warning is logged and the driver alignment is
retained. An alignment-only override does not increase the reported size. Arithmetic overflow
stops recording with an error.

The policy applies to `vkGetImageMemoryRequirements`, the core/KHR `vkGetImageMemoryRequirements2`
variants, and the core/KHR `vkGetDeviceImageMemoryRequirements` variants. All settings default to
zero (disabled). Memory type bits and dedicated-allocation requirements are unchanged.

When a requirements2 output chain reports that an image requires or prefers dedicated allocation,
the image memory requirements are left unchanged, including alignment. This is best-effort: an
application may still choose a dedicated allocation when neither flag is set. If a handle-based
requirements query was increased and the application later requests a dedicated allocation for
that image, GITS logs a warning; the application has already received the increased value, so the
recorder cannot undo that decision. Create-info-based requirement queries have no image handle to
correlate with a later allocation, so they cannot produce this warning.

The options increase recording-time memory consumption and does not guarantee replay compatibility
with arbitrary hardware. It does not repair existing streams or change sparse-image requirements.
Existing replay validation remains unchanged.

## Plugins

Plugins can extend the **Vulkan** backend during capture and replay (Windows today). See [Plugins](../Plugins.md) for shared configuration and the [Vulkan plugin catalog](Plugins.md).

# Validation

The `Common.Shared.Validation` group enables `VK_LAYER_KHRONOS_validation` during replay. The same
options enable the D3D12 debug layer for DirectX 12, see the
[DirectX overview](../DirectX/Overview.md#validation).

```yaml
Common:
  Shared:
    Validation:
      Enabled: true
      Severity: Error
      Synchronization: true
      GpuValidation: false
      Log: true
```

```
gitsPlayer.exe --Common.Shared.Validation.Enabled path\to\stream.gits
gitsPlayer.exe --Common.Shared.Validation.Enabled --Common.Shared.Validation.Severity=Warning path\to\stream.gits
```

The layer must be registered on the machine, for example by installing the Vulkan SDK. Replay
stops with an error if it is not. Messages at or above the severity set in `Severity` (`Verbose`,
`Info`, `Warning` or `Error`; `Error` by default) are written to the GITS log (console
and log file) at the matching level: errors as `ERROR`, warnings as `WARNING`, info as `INFO` and
verbose as `TRACE`. When `Common.Shared.Trace.Enabled` is set, they are also written to the trace
file, next to the API call that produced them. Set `Log: false` to write them only to the trace
file, which can help when validation reports many messages. Each line has the form
`[Vulkan][<Severity>][<MessageId>] <text>`, where `<Severity>` is `E` (error), `W`
(warning), `I` (info) or `V` (verbose), for example
`[Vulkan][E][VUID-vkCmdDraw-None-08600] ...`.

The remaining options configure the layer:

| Option | Layer setting | Effect |
|--------|---------------|--------|
| `Synchronization` | `validate_sync` | Synchronization validation |
| `GpuValidation` | `gpuav_enable` | GPU-assisted validation (instruments shaders) |

`Synchronization` is set by default. `GpuValidation` needs a stream that requests Vulkan 1.1 or
later; otherwise the layer disables it and reports why. `GpuValidation` and `Synchronization` have
no effect without `Enabled`; GITS logs a warning when `GpuValidation` is set alone. Repeated
messages are limited by the layer's own `duplicate_message_limit` setting.

GITS passes these options to the layer as `VK_KHRONOS_VALIDATION_<SETTING>` environment variables
of the player process, which only the validation layer reads and which take precedence over
vkconfig and the layer's settings file. GITS logs a warning when it overrides a different value
already set in the environment. The layer reads `VK_LAYER_<SETTING>` before
`VK_KHRONOS_VALIDATION_<SETTING>`; that name is not specific to the validation layer, so GITS only
overrides it when it is already set. Settings not listed here are still configured with vkconfig or
the layer's environment variables. The environment variables are set only while `vkCreateInstance`
runs and are restored afterwards.

```
gitsPlayer.exe --Common.Shared.Validation.Enabled --Common.Shared.Validation.GpuValidation path\to\stream.gits
```

GITS collects the messages through its own debug messenger. Debug messengers that the stream
creates do not log while validation is enabled, so each message is reported once. Validation
slows replay down considerably, and the options have no effect when `Common.Player.Execute` is
disabled. Sub-capture streams recorded with validation enabled do not depend on the validation
layer.

GITS no longer writes `vk_validation.txt`; the same messages are in the log and trace files. The
earlier `Vulkan.Player.ValidationLayer` options are no longer read. GITS logs a warning and
ignores them when a config file still contains them; use the `Common.Shared.Validation` options
instead.

## Validation while recording

The Vulkan recorder does not support `Common.Shared.Validation`. When `Enabled` is set in the
recorder config file, recording stops with an error before the application's instance is created:

- In layer mode, the GITS layer cannot add the validation layer to the chain the loader has
  already built. Enable `VK_LAYER_KHRONOS_validation` with vkconfig or `VK_INSTANCE_LAYERS`
  instead, and leave `Enabled` off.
- In interceptor mode, recorder-side validation is not supported yet.

The recorder config file is shared by all APIs, so DirectX 12 recorder validation must be off to
record Vulkan.

# Sub-capture

Sub-capture trims a stream down to a frame range, producing a smaller,
self-contained stream. See the [sub-capture section](Subcapture.md) for details.

# Host-side commands using `VkDeviceOrHostAddress`

A handful of entry points address their payload through `VkDeviceOrHostAddress[Const]KHR`. On the
`vkCmd*` forms the live union member is `deviceAddress`, which GITS tracks and relocates. On the
host-side forms it is `hostAddress` - a raw capture-process pointer. `vk.xml` attaches no
`selector` to the union, so the generated coder cannot tell which member is live and copies the
union verbatim; the capture-process pointer reaches the player unchanged and dereferencing it
faults inside the driver.

The player therefore skips these commands rather than crash, logging the reason once per command:

| Command | Replay behaviour |
|---------|------------------|
| `vkConvertCooperativeVectorMatrixNV` | A size query (`dstData` null) executes when `srcData` is null too, since then no host pointer can be dereferenced; one carrying a `srcData` is skipped instead, as nothing stops the driver reading it. The conversion form is skipped - its only output is `dstData`, and when that is mapped memory the driver's write is already captured as a mapped-memory update that replays right after, so the converted data still arrives. |
| `vkCopyAccelerationStructureToMemoryKHR`, `vkCopyMicromapToMemoryEXT` | Skipped when `dst` is a host address. Same reasoning: the destination contents, if they matter, come from the recorded memory update. |
| `vkBuildAccelerationStructuresKHR`, `vkBuildMicromapsEXT`, `vkCopyMemoryToAccelerationStructureKHR`, `vkCopyMemoryToMicromapEXT` | Skipped, but **not** repaired - these *read* through the host pointer, and a mapped-memory update cannot supply one, so the target keeps whatever content it had. The recorder reports this at capture time so the problem surfaces before a long capture is finished. |

The asymmetry between the two groups is the direction of the transfer, not whether the data was
captured. `MappedDataMeta` is addressed by memory key and offset, so it can reproduce *contents* at
whatever host address the replay process happens to use. It cannot reproduce a *pointer*. A command
whose host address is a destination is therefore recoverable - the driver's write was captured and
replays into the equivalent memory - while a command whose host address is a source needs that
pointer to be valid, and nothing relocates it even when the bytes themselves are in the stream.

Prefer the device-side `vkCmd*` variants when the application can be configured to use them.


