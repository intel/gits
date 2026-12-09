---
icon: material/microsoft
title: DirectStorage
---

# Overview

**GITS** supports capture and replay of **DirectStorage** commands as part of the **DirectX12** backend.

All the `DSTORAGE_REQUEST_SOURCE_FILE` reads into GPU resources are stored into the **DirectStorageResources.bin** file (part of the GITS stream). This allows **gitsPlayer.exe** to replay the **DirectStorage** commands.

See the diagram below:

```mermaid
graph TB
    subgraph GAME["📁 Application"]
        GAME_EXE["🖥️ Application.exe"]
        GAME_RES["data00.pak<br/>data01.pak<br/>..."]
    end
    subgraph GITS_STREAM_DIR["📁 GITS Stream"]
        GITS_STREAM["stream.gits"]
        GITS_DSTORAGE_BIN["DirectStorageResources.bin"]
    end
    GITS_RECORDER_LIB["📦 gitsRecorder.dll"]
    GITS_EXE["🖥️ gitsPlayer.exe"]
    GAME_EXE --API Stream--> GITS_RECORDER_LIB
    GAME_RES --File Reads--> GITS_RECORDER_LIB
    GITS_RECORDER_LIB --> GITS_STREAM
    GITS_RECORDER_LIB --> GITS_DSTORAGE_BIN
    GITS_STREAM --API Stream--> GITS_EXE
    GITS_DSTORAGE_BIN --File Reads--> GITS_EXE
```

# Notes

- Support for this feature is enabled by default and can be toggled in the config file by using the `DirectX.Recorder.CaptureDirectStorage` option.
- The GITS `d3d12.dll` interceptor must be loaded before the application first uses **DirectStorage**. It hooks `dstorage.dll` as soon as `dstorage.dll` is loaded, which can be before the first **D3D12** call.
- **DirectStorage 1.4** is supported, including `IDStorageFactory1::CreateQueue1`, `IDStorageQueue3::EnqueueRequests`, `IDStorageQueue4::Query1` and `DStorageSetConfiguration2`.
- Custom compression (`DSTORAGE_CUSTOM_COMPRESSION_0`) is not supported.
- Memory source reads (`DSTORAGE_REQUEST_SOURCE_MEMORY`) are not supported.
- Memory destination requests (`DSTORAGE_REQUEST_DESTINATION_MEMORY`) are recorded, but their data is not stored and they are skipped on **gitsPlayer.exe**. **DirectStorage** decompresses them on the CPU and the application consumes the result on the CPU, so they add no GPU work.
- Unsupported requests passed to `IDStorageQueue3::EnqueueRequests` are removed from the batch on **gitsPlayer.exe**. The remaining requests are replayed.
- `IDStorageQueueSubmit` operations are synchronized (cause a Wait) on **gitsPlayer.exe**.
- `IDStorageQueue::EnqueueSignal` and the optional fence of `IDStorageQueue3::EnqueueRequests` are tracked like command queue signals and waits. They take effect at `IDStorageQueue::Submit`.
- Automatic submission of a half full queue is recorded as an `IDStorageQueue::Submit` after the enqueue call that triggered it. **gitsPlayer.exe** therefore submits at the same points, even when it skips some of the requests. During recording, signals and waits included in an automatic submission take effect at the next explicit `IDStorageQueue::Submit`.
- A signal or a batch waiting for a fence that is still pending when a subcapture starts is not restored. **gitsPlayer.exe** logs a warning when recording such a subcapture.
- Execution serialization records a signal, a batch waiting for a fence and the commands enqueued after such a batch at the following `IDStorageQueue::Submit`. Without one they are not serialized and a warning is logged.
