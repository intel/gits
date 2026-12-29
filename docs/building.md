---
icon: simple/compilerexplorer
title: Build GITS
---
# Prerequisites

You will need:

- [Git](https://git-scm.com/)
- [Git LFS](https://git-lfs.com/)
- A **C++ compiler** ([MSVC](https://visualstudio.microsoft.com/vs/features/cplusplus/) on Windows, [GCC](https://gcc.gnu.org/) on Linux; Clang support is planned)
- A **build system** (Make, Visual Studio, Ninja, etc.)
- [CMake](https://cmake.org/)
- [Python 3](https://www.python.org/)

## :simple-linux: Linux

On Linux you will also need:

- **wget**
- Various development headers:
  - **libx11** ([`libx11-dev`](https://packages.debian.org/sid/libx11-dev) on Ubuntu)
  - **libx11-xcb** ([`libx11-xcb-dev`](https://packages.debian.org/sid/libx11-xcb-dev) on Ubuntu)
  - **libwayland** ([`libwayland-dev`](https://packages.debian.org/sid/libwayland-dev) on Ubuntu)
  - **OpenGL** ([`libgl-dev`](https://packages.debian.org/sid/libgl-dev) on Ubuntu)

# Clone the Repository

```bash
git clone https://github.com/intel/gits
git lfs pull
cd gits
```

# Install Python Modules

The required Python modules are specified in the `requirements.txt` file (found on the root of the repository):

```bash
pip install -r requirements.txt
```

Additionally, you may want to use mkdocs-material to work easier with GITS documentation, in which case you would also install modules specified in the requirements.txt file found in Scripts/docs directory:

```bash
pip install -r Scripts/docs/requirements.txt
```

# Generate and Build the Project

Below you can find examples how to build **GITS** for the most common cases. For other configurations (e.g. 32-bit binaries, unusual Python locations, different build systems like Ninja...) please check the relevant documentation on how you need to adjust the commands.

=== "Windows 64-bit Rel."
	```batch
	mkdir build
	cd build
	cmake -A x64 ..\
	cmake --build . --config Release
	```

=== "Linux 64-bit Rel."
	```bash
	mkdir -p build
	cd build
	cmake -DARCH=-m64 ../
	# The `-j` option without an argument sets the number of threads automatically.
	# You can also set it manually, e.g., `-j8` for 8 threads.
	# Lower thread counts decrease RAM usage, which can help with OOM errors.
	cmake --build . --config Release -j
	```

# Install Binaries

Before you can use **GITS** you need to perform the _install step_. Installing in this case means copying files into their destinations and setting up all paths in the configuration file.

To install **GITS** in the folder `<gits-root-folder>\build\dist` use the following command:

``` bash
cd build
cmake --install . --config Release --prefix dist
```

!!! note
	If you move the install folder somewhere else, you will need to manually adjust paths in the config files.

## Running tests

Configure with `WITH_TESTS=ON` to build the Catch2 suites and register them and the Python
generator tests with CTest. Use CMake 3.21 or newer on Windows and 3.20 or newer on Linux
for the commands below. Use the same generator and platform options as for the main build.

```bash
cmake -S . -B build -DWITH_TESTS=ON
cmake --build build --config Release --target gits_tests --parallel
ctest --test-dir build -C Release --output-on-failure
```

Use `-L LevelZero`, `-L OpenCL`, `-L OpenGL`, `-L Vulkan` or `-L common` to run one group, or `-L codegen`
to run only generator tests. Only enabled backends are included. CTest runs each discovered
Catch2 case in a separate process. Use `-N` to list cases and `-R` to filter by name.

## Optional CMake options

| Option | Default | Description |
| ------ | ------- | ----------- |
| `WITH_VULKAN` | `ON` | Build the Vulkan backend. |
| `WITH_DIRECTX` | `ON` | :material-microsoft-windows: Build the DirectX backend. |
| `WITH_OPENGL` | `ON` | Windows x64 and x86-64 Linux only. Build the new, experimental OpenGL backend. |
| `WITH_OPENCL` | `ON` | Windows x64 only. Build the work-in-progress OpenCL backend: the code generator, recorder, interceptor, OpenCL layer (`Recorder\OpenCLLayer\ClLayer_opencl_GITS_recorder.dll`, not registered with the OS at install time), and player. The player replays supported commands through an OpenCL driver and can trace them; set `Common.Player.Execute` to `false` for driver-free, decode-only playback. |
| `WITH_LEVELZERO` | `ON` | Windows x64 only. Build the work-in-progress Level Zero backend: the code generator, recorder, an interceptor (`Recorder\FilesToCopyL0\ze_loader.dll`) that stands in for the Level Zero loader next to the application and forwards every call to the real loader that `Common.Recorder.LibL0` names, the Level Zero plugins, and player. The player replays supported commands through a Level Zero driver and can trace them; set `Common.Player.Execute` to `false` for driver-free, decode-only playback. |
| `WITH_GUI` | `ON` | :material-microsoft-windows: Build with all GUI components: Launcher & Studio |
| `WITH_TESTS` | `OFF` | Build the C++ test suites and register C++ and Python tests with CTest. |
| `SKIP_INSTALL_PATH` | `OFF` | Leave installation-path placeholders in staged configs for packaging. On Windows this also skips Vulkan layer registration during staging. |
| `REGISTER_VULKAN_LAYER` | `ON` | :material-microsoft-windows: When `ON`, the install step registers the Vulkan GITS recorder layer (`Recorder\VulkanLayer\VkLayer_vulkan_GITS_recorder.json`) with the OS. |
| `SKIP_THIRDPARTY_FETCH` | `OFF` | Skip fetching third-party dependencies. |
| `OFFLINE_MODE` | `OFF` | Offline Mode: no download of third party libraries, assuming folders are prepopulated. |

Find how to use GITS with the [GITS Launcher](usingLauncher.md) or via [cli](usingCLI.md).
