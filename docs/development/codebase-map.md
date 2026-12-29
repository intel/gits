---
title: Codebase Map
icon: material/file-tree
---

# Codebase Map

This page gives a short map of the repository layout so you can find where implementation lives for each component.

## Shared runtime components

| Directory | Contents |
|-----------|----------|
| `common/` | Shared C++ code used across APIs (e.g. configuration, imgui_common). |
| `player/` | Shared player entry point and utilities (`playerMain.cpp`, `player.cpp`, window/display helpers, statistics). API-specific player code lives in each API folder. |
| `recorder/` | Shared recorder library: process exit hooks, configuration entry point and utilities (`recorderExitHooks.cpp`, `recorderIface.cpp`). API-specific recorder code lives in each API folder. |
| `plugins/` | Plugin build and API-specific plugins (e.g. DirectX plugins under `plugins/DirectX/`). |
| `launcher/` | Launcher component (application used to configure capture and playback sessions). |
| `ccode/` | CCode runner — the standalone C++ project produced by stream-to-CCode export. Contains `main.cpp`, window/data services, and a `directx/` subdirectory with generated DX12 replay code. |

## API implementation (one folder per API)

Each graphics API has its own directory under `apis/` with recorder, player, and API-specific layers or plugins.

| Directory | Contents |
|-----------|----------|
| `apis/DirectX/` | DirectX 12 recorder, player, layers (e.g. resource_dumping, subcapture, ccode), and common utilities. Windows x64 only. |
| [`apis/Vulkan/`](codebase-map-vulkan.md) | Vulkan implementation (current recording/replay backend). Streams are tagged `API_VULKAN` and replay through the Vulkan path. |
| `apis/OpenGL/` | Work-in-progress new OpenGL implementation. Streams are tagged `API_OPENGL` and replay through the OpenGL path. It replaced the older OpenGLLegacy backend, which has been removed. |
| `apis/OpenCL/` | Work-in-progress OpenCL implementation. So far it has a code generator driven by the Khronos OpenCL XML registry (`cl.xml`), which `codegen/supplementary_cl.xml` supplements with driver functions the registry lacks; a recorder, linked into the GITS recorder library, that forwards the commands of applications to the real OpenCL library, sending those the library does not export to the driver of the object they are called with, and records them into a stream; an interceptor that stands in for the OpenCL library and hands every command to the recorder; a layer for the Khronos OpenCL ICD loader, which does the same for the commands the real OpenCL library passes through it; a trace layer that the recorder and the player share; and a player, linked into the GITS player library, that decodes the commands of a stream, traces them and gives them to the OpenCL driver again. Windows x64 only. |
| `apis/LevelZero/` | Work-in-progress Level Zero implementation. So far it has a code generator driven by the specification metadata of the Level Zero loader (`scripts/spec_metadata/input.json`) and the loader's headers; a recorder, linked into the GITS recorder library, that forwards the commands of applications to the real Level Zero loader and records them into a stream; an interceptor that stands in for the loader, exporting what the loader exports: it hands every command to the recorder, forwards the loader's own functions to the real loader, and puts its own commands into the tables of function pointers the loader fills; a generated trace layer (`layers/trace`) that the recorder and the player share; a service that loads the Level Zero plugins of `plugins/LevelZero/` (`common/services`), whose layers get the commands in the recorder, with or without a stream, and in the player; and a player, linked into the GITS player library, that decodes the commands of a stream, traces them and gives them to the Level Zero driver again. Windows x64 only. |

## Scripts and documentation

| Directory | Contents |
|-----------|----------|
| `Scripts/` | Python scripts for code generation, docs (e.g. MkDocs), CI helpers, and other tooling. |
| `docs/` | User and developer documentation (MkDocs). Key entries: `index.md`, `building.md`, `usingCLI.md`, `documentation/terminology.md`, `development/project.md`, `development/codebase-map.md`. |

## Build support

| Directory | Contents |
|-----------|----------|
| `CMakeLists.txt` | Top-level CMake project; defines options `WITH_VULKAN`, `WITH_OPENGL`, `WITH_OPENCL` (Windows x64), `WITH_LEVELZERO` (Windows x64), `WITH_DIRECTX` (Windows x64), `WITH_GUI`, etc. |
| `cmake/` | CMake modules and helpers |
| `requirements.txt` | Python dependencies for scripts and codegen |
| `mkdocs.yml` | MkDocs configuration for the documentation in `docs/` |
| `third_party/` | Vendored dependencies (e.g. imgui, yaml-cpp, lz4, zstd, Detours, Vulkan-Headers, AgilitySDK, DirectStorage, DirectXTex, json, stb, tbb, xess, and more). Managed via `dependencies.yaml`. |


## Build outputs

| Directory | Purpose |
|-----------|---------|
| `build/` | Typical CMake build directory (configurable). |
| `build/dist` | Typical CMake install directory (configurable). |

## Notes

- **Recorder/Player/Stream concepts** → [terminology](../documentation/terminology.md)
- **Conventions and style** → [project guide](project.md)
- **Generated files** → Any file whose name ends with `Auto`; do not edit by hand—change sources and regenerate.
