# OpenCL Backend

This directory contains the work-in-progress OpenCL backend. So far it intercepts the OpenCL calls
of an application, forwards them to the real OpenCL library and records them into a stream.
`gitsPlayer` decodes such a stream, traces its commands and gives them to the OpenCL driver
again; see [Player](#player) and [Not implemented yet](#not-implemented-yet).

The backend is built by default (`WITH_OPENCL`) on Windows x64, the only platform it supports so
far.

Files ending in `Auto` are generated. Edit the corresponding Mako template or Python generator in
`codegen/` and regenerate instead of editing generated output.

## Layout

| Folder             | Contents |
| ------------------ | -------- |
| `codegen/`         | The code generator: Python modules, Mako templates and the supplementary registry. |
| `common/types/`    | `clTypes.h`, the one header through which the backend sees the OpenCL API, the generated declarations of what the Khronos headers lack, `contextProperties.h`, which finds the platform in a list of context properties and the properties that share an object of another API with the context, and `memProperties.h`, which finds the devices in a list of the properties of a memory object and the flags Intel's driver takes from it. |
| `common/dispatch/` | The dispatch table of real functions and the routing of calls to the driver an object belongs to. |
| `common/layer_interface/` | What a stream holds of a command: the command classes, their layout in a stream and the layer interface. |
| `common/services/` | The mapping between the handles of the objects of an application and their keys in a stream, in both directions. |
| `layers/trace/`    | The layer that writes the commands to the trace files, for the recorder and the player. |
| `recorder/`        | The OpenCL recorder, a static library linked into the GITS recorder library (`gitsRecorder`): the wrappers of the commands and what gives them to the stream. |
| `interceptor/`     | The interceptor, an `OpenCL.dll` that an application loads in place of the real one. |
| `layer/`           | The layer, a library that the real `OpenCL.dll` loads and passes the calls of the application through. |
| `player/`          | The OpenCL player, a static library linked into the GITS player library (`gitsPlayer`): the runners of the commands of a stream. |

## How a call reaches the driver

1. A call of the application arrives at the recorder's wrapper of the command in one of three
   ways:
    - through an export of the interceptor, a generated trampoline that forwards to the wrapper,
    - through the layer: the real OpenCL library, the ICD loader, calls the function the layer
      gave it for the command, which is the wrapper,
    - directly, when the application calls a function it obtained from
      `clGetExtensionFunctionAddress` or `clGetExtensionFunctionAddressForPlatform`, which is
      the wrapper as well.
2. The wrapper logs the name of the command and calls the real function through the dispatch
   table. When a stream is recorded, it records the call as well; see [Recording](#recording).
3. The dispatch table holds one real function per command. The first call of a command asks for
   the real function where the calls of the process come in. The interceptor answers with the
   export of the ICD loader. The layer answers with the function the loader gave it for the
   command, which belongs to the next layer or to the loader itself. Either way the loader
   sends the call to the driver that owns the objects passed in.
4. The loader has the core API and a few Khronos extensions only, as its exports and in the
   table it gives to a layer. Every other function exists once per driver, as the pointer the
   driver returns for its name. The dispatch table keeps these per driver and sends a call to
   the function of the driver that owns the object the command is called with, identified by the
   ICD dispatch pointer every OpenCL object starts with. A call with a null object, or with an
   object of a driver the function was not obtained from, fails with an OpenCL error and reaches
   no driver.

## Recorder, interceptor and layer

The calls of an application enter GITS through one of two libraries:

- The **interceptor** is an `OpenCL.dll` that the application loads in place of the real one.
- The **layer** is a layer of the Khronos ICD loader (the `cl_loader_layers` extension): the real
  `OpenCL.dll` loads it when it is told to and sends every call through it. The application keeps
  using the real library. It is an OpenCL layer, as `apis/Vulkan/layer` is a Vulkan layer, and
  not a GITS layer in the sense of `common/layer_interface`.

The recorder owns everything that does not depend on how the calls came in:

- the dispatch table and the routing by driver (`common/dispatch/`, linked into the recorder),
- the wrappers of all intercepted commands,
- the handling of the two extension function lookups: which pointer the application gets, and
  which driver a returned function is bound to,
- recording: the stream and the position of each command in it,
- logging and configuration, which the GITS recorder library sets up when it is loaded.

The interceptor and the layer each receive the calls, load the recorder, and give it the source
of real functions. Their interface to the recorder is `recorder/include/recorderInterface.h`:

- `GITSRecorderOpenCL()`, exported by the GITS recorder library, returns the `IRecorder`.
- `IRecorder::SetRealFunctionLookup()` hands the recorder a function that returns the real function
  of a command by name, together with the name the log refers to the caller by. The recorder
  forwards to the functions of the first such source for as long as the process runs, and
  its answer tells a later caller so.
- `IRecorder::GetWrapper()` returns the recorder's wrapper of a command by name.
- `IRecorder::LogInfo()` and `IRecorder::LogWarning()` write to the GITS log, which only the
  recorder library has.

Each of them loads the recorder itself, with the loader the other backends use (`CGitsLoader`),
which is compiled into both libraries as it is into the Vulkan interceptor and layer. The few
functions that load the recorder and report a failure are in `recorder/include/recorderLoader.h`,
a header both include. The loader reads `gits_config.yml` from the directory of the library that
loads the recorder, or from `GITS_CONFIG_DIR` if that is set, and loads `gitsRecorder` from the
`InstallationPath` given there. The interceptor or the layer and the recorder library then stay
loaded until the process ends. If loading fails, the failure is reported on the standard error
stream and to an attached debugger, and the process ends.

### Interceptor

The interceptor (`interceptor/interceptorCustom.cpp`) loads the recorder on the first OpenCL
call. It then opens `OpenCL.dll` of the Windows system directory and gives the recorder a lookup
of its exports.

### Layer

The layer (`layer/layerCustom.cpp`) implements the four entry points of `cl_loader_layers`, which
are its only exports. An ICD loader that is told about the layer asks for its description with
`clGetLayerInfo` and initializes it with `clInitLayer` or `clInitLayerWithProperties`, depending
on the version of the loader.

- **Dispatch table.** The loader passes its ICD dispatch table, the `cl_icd_dispatch` of
  `CL/cl_icd.h`, and the number of its entries. The layer loads the recorder, gives it a lookup
  into a copy of that table, and returns a table that holds the recorder's wrapper wherever the
  loader has a function. The two extension function lookups are entries of the table, so every
  other function reaches the application as a wrapper too, as it does with the interceptor.
- **Tables of different sizes.** The table of the loader can be shorter or longer than the one
  GITS was built with. The layer forwards the entries both have and returns null for the rest of
  its own; the loader calls its own function wherever a layer returns null. Calls to entries
  that only the loader has are not observed, and the log has a warning that says how many there
  are.
- **Members of the table.** The registry declares the table as an opaque type, so its members
  and their order come from the header. The generated `layer/layerDispatchAuto.h` makes the
  compiler look for a member of the table for every intercepted command. The build fails if a
  member does not have the type of its command, and if the header has a member that is not an
  intercepted command.
- **Unloading.** The layer keeps the loader that initialized it loaded, so it is initialized once
  per process and `clDeinitLayer`, which a loader calls before it is unloaded, has nothing to
  undo. If another OpenCL library in the process initializes the layer again, it gets a table
  without functions; GITS does not observe the calls made through that library, and the log has
  a warning.

### Interceptor and layer in one process

The recorder forwards to the real functions of whichever of the two gives it a source of real
functions first. It tells the other one that another source is in use and logs a warning that
names both. Each call is still handled once:

- A layer that comes second returns a table without functions to the loader. The calls it
  would receive may have been through the recorder already, on their way from the interceptor
  to the OpenCL library, and the layer cannot tell which. The calls are observed once, through
  the interceptor; calls that reach that OpenCL library in another way are not observed.
- An interceptor that comes second forwards its calls to the recorder as it always does: they
  come from the application, so the recorder has not handled them yet. The recorder sends
  them to the real functions it has from the library that came first.

It is different if the two are configured with different copies of the GITS recorder library.
The copy that is asked first claims the OpenCL calls of the process, and the other copy refuses
its caller, so that no call is handled by two recorders. A refused layer returns a table
without functions. A refused interceptor has no recorder to forward its calls to: it reports
that on the standard error stream and ends the process.

## Code generation

The `OpenCL_codegen` target runs `codegen/generator.py` when the backend is built. Everything is
derived from the registry on each run; the repository keeps no transcription of it.

Inputs:

- `third_party/OpenCL-Docs/xml/cl.xml`, the Khronos OpenCL XML registry. The OpenCL-Docs
  repository is fetched when CMake configures the project, at the commit pinned in
  `third_party/dependencies.yaml`.
- `codegen/supplementary_cl.xml`, a registry in the schema of `cl.xml` that describes driver
  functions the Khronos registry lacks. The generator always merges it.
- Further supplementary registries passed with `--supplementary-xml`.


The generated code is compiled against the Khronos headers in `third_party/OpenCL-Headers`,
fetched and pinned the same way.

Outputs:

| File                                     | Contents |
| ---------------------------------------- | -------- |
| `common/types/clSupplementaryAuto.h`     | C declarations of what the supplementary registries add. |
| `common/dispatch/clDispatchAuto.h/.cpp`  | The dispatch table, the resolution of real functions and the generated routes by driver. |
| `common/layer_interface/commandIdsAuto.h` | The identifiers of the commands in a stream. |
| `common/layer_interface/commandIndexAuto.h` | The enabled commands numbered from 0 in the order of their names, with their names, for a layer that keeps something for each command. |
| `common/layer_interface/commandsAuto.h` | A class for each enabled command, holding its arguments. |
| `common/layer_interface/commandCodersAuto.h/.cpp` | The layout of each enabled command in a stream. |
| `common/layer_interface/commandSerializersAuto.h/.cpp` | The serializers that give a command to the stream writer. |
| `common/layer_interface/handleTypeIndexAuto.h` | The handle types, numbered: the handles of each type are mapped to keys apart from the others. |
| `common/layer_interface/layerAuto.h` | The layer interface: a function before and after each enabled command. |
| `recorder/recorderWrappersAuto.cpp`      | The recorder's wrappers and their lookup by name. |
| `recorder/encoderLayerAuto.h/.cpp`       | The layer that writes each enabled command to the stream. |
| `layers/trace/traceLayerAuto.h/.cpp`     | The layer that prints each enabled command as a line of a trace. |
| `player/commandRunnersAuto.h/.cpp`       | The runner of each enabled command: it decodes the command, gives it to the layers of the player and calls the driver with it. |
| `player/openCLCommandFactoryAuto.cpp`    | The creation of the runner of a command from its identifier. |
| `interceptor/interceptorAuto.cpp/.def`   | The interceptor's trampolines and its export list. |
| `layer/layerDispatchAuto.h`              | The search for the members of the ICD dispatch table among the intercepted commands. |
| `layer/layerAuto.def`                    | The export list of the layer: its entry points. |

The generator prints a summary of what it covered: the number of commands, the excluded ones with
the reason, what the recorder, the interceptor and the layer each get, how the commands are
routed, how many are enabled for capture and what the others lack.

## Tests

The [OpenCL tests](../../tests/apis/OpenCL/) need no OpenCL driver. Configure with
`-DWITH_OPENCL=ON -DWITH_TESTS=ON`. From the repository root, build the tests and run the
OpenCL label (replace `build` and `Release` with your build directory and configuration):

```shell
cmake --build build --config Release --target gits_tests
ctest --test-dir build -C Release -L "^OpenCL$" --output-on-failure
```

`OpenCL_common_tests` covers command coders, services, trace formatting and subcapture.
`OpenCL_player_tests` exercises replay with fake driver functions. `OpenCL_recorder_tests`
checks recorder services, handle keys and callbacks. `OpenCL_recorder_wrappers_tests` runs
with tracing enabled in a separate process. `OpenCL_plugin_tests` covers the plugins except
Dump, whose tests replace the global allocation functions and run in `OpenCL_dump_tests`.

The names in brackets below are Catch2 tags;
pass one to the corresponding executable to select a suite, for example
`OpenCL_common_tests.exe "[commandCoders]"`.

With `WITH_TESTS=ON`, the generator writes `commandCodersTestAuto.cpp` to the build
directory under `apis/OpenCL/codegen`. It checks the round trip of each enabled command.

To run just the Python generator tests from the repository root:

```
python -m unittest discover -s tests/apis/OpenCL/codegen
```

## Commands

Every command of the merged registry is intercepted unless its extension is excluded. For each
intercepted command the generator needs a route to the driver, and stops with an error if it has
none.

- **Excluding.** `codegen/command_exclusion.py` lists the extensions whose commands are not
  intercepted, each with the reason. These are `cl_khr_icd` and `cl_loader_layers`: entry points
  that a driver or a layer implements for the ICD loader, which applications do not call and
  which a stand-in for the OpenCL library must not export.
- **Entry points of the layer.** The commands of `cl_loader_layers` are what the layer exports.
  They are written by hand, and `LAYER_ENTRY_POINTS` in `codegen/generator_cl_layer.py` names
  them. The generator stops if the registry and that list differ.
- **Routing.** `codegen/command_routing.py` states which object selects the driver of a command.
  By default it is the first object the command takes by value. `CUSTOM_DRIVER_KEYS` names the
  object for commands that take it in another way, `LIBRARY_COMMANDS` lists the commands that
  belong to the OpenCL library as a whole, and `DISPATCH_CUSTOM_COMMANDS` lists the commands
  whose driver cannot be told from their arguments; their routes are written by hand in
  `common/dispatch/clDispatchCustom.cpp`.
- **Enabling for capture.** No list names the commands GITS captures.
  `codegen/command_support.py` derives them: a command is enabled once all of its parameters
  and its return value are described, and a command of an extension once its extension is in
  `SUPPORTED_EXTENSIONS` as well. A command of a group of the supplementary registry that is
  no extension a driver reports, such as `Commands.intel_unregistered`, is named in
  `SUPPORTED_COMMANDS` instead, so that the other commands of the group stay out.
  `cl.xml` gives C declarations only, so three modules state
  the rest, by a rule for the parameters that follow a naming convention of the API and by an
  entry for the others:
    - `codegen/pointer_metadata.py`: whether a command reads or writes through a pointer, and
      how much.
    - `codegen/handle_metadata.py`: whether a command creates the object behind a handle, gets
      one that exists, or looks it up, retains or releases it.
    - `codegen/info_query_metadata.py`: the values of the information queries that are
      handles, pointers or numbers as wide as a pointer, taken from the tables of the OpenCL
      specification. Only the queries of a command listed there are captured.

  To enable a command, add the metadata it lacks. The summary of the generator counts the
  commands that are not enabled by what they lack.
- **Command identifiers.** A stream identifies a command by a number. `codegen/command_ids.py`
  gives a command its number when it is first enabled for capture and writes it to
  `codegen/command_ids.json`, which is checked in. A number is never changed or given to another
  command, also when its command is no longer enabled, because streams hold it. Commit the table
  together with the change that enables a command.
- **Adding a function the Khronos registry lacks.** Describe it in `codegen/supplementary_cl.xml`,
  following the rules in the comment at the top of that file: declare its types and constants
  before use, and require the command from an extension of the same file. The generator then
  treats it like any other command. A supplementary registry may not redefine anything `cl.xml`
  defines; once Khronos registers an entry, remove it from the supplementary registry. Describe a
  function only from public sources of its driver, and give the source in the registry.
- **Hand-written wrappers.** `CUSTOM_WRAPPER_COMMANDS` in `codegen/generator_recorder.py` lists the
  commands whose wrappers are written by hand in `recorder/recorderWrappersCustom.cpp`: the two
  extension function lookups and `clSetKernelArg`. A wrapper written by hand that records its
  command with its arguments uses the generated command class, which exists only while the
  command is enabled; `CUSTOM_WRAPPERS_OF_ENABLED_COMMANDS` names such commands, and the
  generator stops if one of them is not enabled.

## Commands in a stream

`common/layer_interface/` holds what a stream contains of a command.

- **Command classes.** `commandsAuto.h` has one class per enabled command, derived from `Command`
  in `command.h`, which carries the key of the command and the thread that called it. A class
  has one member per parameter and `m_Return`. The types of the members are in `arguments.h`:
  a value, a handle with its key, an array, an array of handles, an array of arrays, a pointer
  kept as an address, and classes written by hand for the parameters a rule cannot describe.
  The constructor copies what the command reads; what the command writes is captured after the
  call.
- **Handles.** A handle is an address that is valid only in the process that recorded it. A
  stream holds the key of the object instead, a number that names one object throughout a
  stream. Key 0 stands for a null handle.
- **Layout.** `argumentCoders.h` and the generated `commandCodersAuto.cpp` define the bytes of a
  command: its key, its thread and its members in the order of the class. A value is its own
  bytes, a handle is its key, and everything a pointer leads to starts with a byte that says
  whether the pointer was null, followed by the number of elements and the elements. Read
  `argumentCoders.h` for the classes written by hand. `commandSerializersAuto.h` wraps the
  encoding of a command for the stream writer.
- **Widths.** A count takes 64 bits. So does every number whose type is as wide as a pointer:
  `size_t`, `intptr_t`, `uintptr_t` and the types declared from them, such as
  `cl_context_properties`. Its width in a stream does not depend on the process that recorded
  it, unlike in the streams of the other APIs. `STREAM_TYPES` in `codegen/command_support.py`
  gives the argument of such a parameter a type of 64 bits, and the coders of the classes
  written by hand widen what they hold. That includes the values of the information queries
  that `codegen/info_query_metadata.py` lists as sizes; the value of a query the OpenCL
  specification does not describe, such as one of a vendor's extension, is held as the bytes
  the driver wrote.
- **Decoding.** A decoder takes the stream at its word, as the decoders of the other APIs do.
  It refuses, with an exception, only what it could not hold: a content type it does not
  know, and a count whose size in bytes does not fit.
- **Layers.** `layerAuto.h` declares `Layer`, with a `Pre` and a `Post` function for each enabled
  command, for `UnsupportedCommand`, `BlockingCallReturnedCommand`, `UsmMemoryUpdateCommand`,
  `UsmWriterEventCommand` and `BufferContentsCommand`, called before and after the driver.
  The state restore of a subcapture writes `BufferContentsCommand`; the recorder writes the
  others.
- **Test.** `[commandCoders]` checks the layout: the bytes of each argument class
  against bytes written out in the test, and for every enabled command that decoding what was
  encoded gives the same command, for 200 passes with reproducible random contents.

## Recording

The recorder records a stream when `Common.Recorder.Enabled` is set in `gits_config.yml`, which
it is by default. Otherwise it forwards the calls and records nothing.

- **Stream.** `CaptureManager` (`recorder/captureManager.cpp`) gives the commands to the stream
  writer that the recorders of all APIs share (`common/stream`). The first OpenCL call of the
  application opens the stream, `stream.gits` in the directory that
  `Common.Recorder.DumpDirectoryPath` names, and the GITS recorder library closes it when the
  process exits. The header of the stream names OpenCL as its API, and OpenGL or Vulkan as well
  when their interceptor records into it (see [Sharing with OpenGL](#sharing-with-opengl) and
  [Sharing with Vulkan](#sharing-with-vulkan)). The OpenCL recorder writes none of the commands
  that the streams of all APIs share.
- **Order.** A wrapper reserves the position of its command in the stream, the command key,
  before it calls the driver, and records the command after the driver returned. The stream
  therefore has the commands of all threads in the order in which the application called
  them, each with the thread that made the call. A command that waits for others reserves
  its key when the driver returned instead, after the commands other threads made while it
  waited: `clWaitForEvents`, `clGetEventInfo` and `clGetEventProfilingInfo`. The player plays
  the stream in order and would otherwise wait for a command it has not reached, such as the
  `clSetUserEventStatus` of another thread. An allocation of unified shared memory reserves
  its key when the driver returned as well, so that it follows the free of memory at the same
  address that another thread made meanwhile. A blocking call of an enqueue (`blocking_read`,
  `blocking_write`, `blocking_map` or `blocking_copy` other than `CL_FALSE`) keeps the key of
  its call, so that its queue gets the commands in the order of the stream, and the recorder adds a
  `BlockingCallReturnedCommand` where the call returned, as DirectX 12 streams have a
  `WaitForFenceSignaledCommand` where a wait for a fence ended (see [Player](#player), Blocking
  calls). So does `clFinish`, which waits for the commands its queue got before the call and
  not for those other threads enqueue while it waits (`QUEUE_WAITS` in
  `codegen/generator_recorder.py`).
- **Commands that are enabled.** The wrapper of an enabled command records it with its
  arguments. It constructs the command class, which copies what the command reads, calls the
  driver, and copies what the command wrote. An error code and the object a command returns
  are always captured; everything else a command writes is captured only if the command
  succeeded, because it is undefined otherwise. Of a command that failed, the stream holds
  which of those pointers the application passed, so that the command fails in the same way
  when it is played. The wrapper then gives the command to the layers of `CaptureManager`;
  the last one, the generated `EncoderLayer`, writes it to the stream.
- **Objects.** Every object has a key: a new one from `CaptureManager::CreateHandleKey()` when a
  command creates the object, and the same one whenever a later command takes or returns it.
  `HandleMapService` (`common/services/handleMapService.h`) maps the handles to the keys, the
  handles of each type apart from the others, and the wrappers keep it up to date through
  `recorder/include/handleArgumentUpdaters.h`, as the Vulkan and OpenGL recorders do. An object
  whose creation the recorder did not observe gets its key where a stream has it first: a
  platform or a device, which no command creates, and the object of a command that is not
  enabled. A `clRelease*` command is the exception: an object the recorder does not know gets
  a key for that command only, and its handle is not mapped. Without recording, objects get
  keys only if an enabled layer reads them (`Layer::UsesHandleKeys`, true unless a layer says
  otherwise, as Statistics and Benchmark do; `CaptureManager::MapsHandles`). Otherwise only
  contexts and semaphores get keys, for the check of host memory and for exported handles; the
  other objects have the key 0, and the recorder does not ask the driver what a kernel
  argument takes.
- **Lifetime of objects.** A driver uses the address of an object that ceased to exist for a
  later one, so the mapping of a handle is removed with its object. OpenCL objects are reference
  counted, and no command says of itself that it releases the last reference. The recorder
  therefore counts the references the application holds (`ReferenceCountService`): one from
  the command that created the object, one more for each `clRetain*` and one less for each
  `clRelease*` that succeeded. With the last one the mapping is removed, and a handle the
  stream has after that is a new object with a new key. That includes an object the driver
  keeps for its own use and returns from a query later, such as the program of a kernel. A
  sub-buffer keeps its buffer, so it counts as one more reference to the buffer until its own
  last reference is released; so does an image made of a buffer or of another image. The
  wrappers hold no lock while the driver runs, because the driver may call back into the
  application; a mapping is removed only while it still holds the key of the object that
  ended, so that the object another thread created at the address meanwhile keeps its own.
- **Counts.** A command that fills an array reports the number of elements through a pointer
  the application may leave null. The recorder needs the number to copy the array, so the
  wrapper passes the driver a pointer of its own in that case. It does so only if the
  application passed an array; the application never sees the difference.
- **Kernel arguments.** `clSetKernelArg` takes a number, a struct, a memory object and a sampler
  in the same way, as bytes. Its wrapper, written by hand, asks the driver what the argument
  of the kernel takes (`clGetKernelArgInfo`) and records a memory object or a sampler by its
  key. A pointer to global or constant memory takes a buffer, an argument with an access
  qualifier is an image or a pipe, and an argument of the type `sampler_t` is a sampler
  (`recorder/include/kernelArgKindService.h`). A sampler whose type the program declares
  through a typedef has nothing that tells it from a number and is recorded as data. The
  driver is asked once for each argument of a kernel the recorder saw created. An object
  that has no key yet gets one only after the driver accepted the command.
- **Kernels without argument information.** The OpenCL specification promises the information
  for a program built from source with `-cl-kernel-arg-info`; a driver may have it in other
  cases too. Where the driver reports `CL_KERNEL_ARG_INFO_NOT_AVAILABLE`, the wrapper takes a
  value of the size of a handle for an object if it is the handle of a memory object or
  sampler that has a key, and logs one warning that it does so. A memory object or sampler
  without a key is then recorded as data.
- **Mapped buffers.** `clEnqueueMapBuffer` returns the address at which the application
  reads and writes a region of a buffer, until `clEnqueueUnmapMemObject` gives the region
  back to the driver. The stream holds the address the map returned. The wrappers of both
  commands are written by hand (`recorderWrappersCustom.cpp`): a map that succeeded
  remembers the size of its region and whether it was mapped for writing (`CL_MAP_WRITE`
  or `CL_MAP_WRITE_INVALIDATE_REGION`). The unmap of a region mapped for writing records
  the whole region before it calls the driver, so the stream has what the application wrote
  (`MappedPointerArgument`); the unmap of a region mapped for reading only records the
  address only. Images are mapped the same way (see Images).
- **Images.** `clCreateImage`, `clCreateImageWithProperties`, `clCreateImage2D` and
  `clCreateImage3D` record the format (`ImageFormatArgument`), the description
  (`ImageDescArgument`, which holds the key of the buffer or image an image is made of) and,
  for an image created with `CL_MEM_USE_HOST_PTR` or `CL_MEM_COPY_HOST_PTR`, the memory the
  image takes (`ImageHostMemoryBytes`). Its size comes from the description and from the
  size of a pixel of the format (`common/layer_interface/imageSize.h`). Without host memory,
  or with a null pointer, the size is not computed, and the driver decides about the format
  and the dimensions. A size the recorder cannot compute, for a format that table lacks or for
  dimensions that do not fit into memory, copies nothing: the driver reports its error, which
  is recorded, and if it creates the image anyway, the recorder stops with an error, because
  it cannot copy the memory of the image (`CountHostBytes`; the same holds for the rectangle
  of `clEnqueueWriteBufferRect`). The player keeps the memory of an image created
  with `CL_MEM_USE_HOST_PTR` as long as the image exists, as it does for a buffer.
  `clGetSupportedImageFormats` records the formats the driver wrote.
- **Memory objects with Intel's properties.** `clCreateBufferWithPropertiesINTEL`, of
  `cl_intel_create_buffer_with_properties`, and `clCreateImageWithPropertiesINTEL`, which
  Intel's driver returns by name without an extension, are recorded and replayed as
  `clCreateBufferWithProperties` and `clCreateImageWithProperties`: the properties
  (`MemPropertiesArgument`, with the device of `CL_MEM_DEVICE_ID_INTEL` by its key), the
  memory of the host, the format and the description. The driver adds the value of
  `CL_MEM_FLAGS` among the properties to the flags, so whether a command reads or uses memory
  of the host comes from both (`IntelMemFlags` in `common/types/memProperties.h`), in the
  recorder and in the player, which keeps the memory of such an object created with
  `CL_MEM_USE_HOST_PTR`. The player reaches both commands through the lookup the stream holds,
  as the application did.
- **Sub-devices.** `clCreateSubDevices` records the properties of the partition
  (`DevicePartitionPropertiesArgument`: `CL_DEVICE_PARTITION_EQUALLY`,
  `CL_DEVICE_PARTITION_BY_COUNTS` with its list of counts, or
  `CL_DEVICE_PARTITION_BY_AFFINITY_DOMAIN`) and gives each sub-device a new key, in the order
  the driver returned them. The player maps the sub-devices it creates to these keys in the
  order its driver returns them, so contexts, queues, programs and queries such as
  `CL_DEVICE_PARENT_DEVICE` reach the same sub-device. `clRetainDevice` and `clReleaseDevice`
  count the references of a sub-device as of any other object; a root device, which no command
  creates, keeps its mapping. When the device of the replay cannot be partitioned as the
  recorded one was, because the partition fails or creates another number of sub-devices, the
  player stops with an error that names the partition types and the maximum number of
  sub-devices of the device: the stream's later commands need these sub-devices. The commands
  of `cl_ext_device_fission`, `clCreateSubDevicesEXT`, `clRetainDeviceEXT` and
  `clReleaseDeviceEXT`, are recorded and replayed in the same way, with the properties of that
  extension (`DevicePartitionPropertiesExtArgument`: 64-bit numbers, and a list of names that
  ends with `CL_PARTITION_BY_NAMES_LIST_END_EXT`); a subcapture counts the references of such a
  sub-device with `clRetainDevice` and `clReleaseDevice`.
  `[commandCoders]` checks the coding of the properties and `[replayArguments]` when the
  player stops.
  The memory a command reads or writes for a region of an image takes as many bytes as the
  region does, where the size of a pixel is what the driver reports for the image
  (`common/dispatch/imageQuery.h`): the wrapper of `clEnqueueWriteImage` asks for it and copies
  the memory, the player asks for it to size the memory a read fills. A rectangle of a buffer
  (`clEnqueueReadBufferRect`, `clEnqueueWriteBufferRect`) needs only its own arguments.
  Origins and regions have three coordinates, but for the origin of a region of a mipmapped 2D
  image array or 3D image (`cl_khr_mipmap_image`), whose fourth coordinate is the mip level:
  the wrappers ask the driver for the type of the image and its number of mip levels and
  capture four coordinates then (`ImageOriginCount`), which the player passes as they are. An
  image is mipmapped with more than one level: `num_mip_levels` 0 and 1 both create a single
  level, of which the drivers read no fourth coordinate.
  `clEnqueueMapImage` is mapped like a buffer: the wrapper remembers the region, whose size
  comes from the pitches the driver returned, and the unmap of a region mapped for writing
  records it.
- **Shared virtual memory and unified shared memory.** See
  [SVM and USM](#shared-virtual-memory-and-unified-shared-memory).
- **Tests.** `[handleMapService]` and `[recorderServices]` check the
  mapping of handles, the reference counts, also from several threads, what kernel arguments
  take, the counts of written elements, the pages of unified shared memory the host wrote, and
  the memory and image writes of objects created with `CL_MEM_USE_HOST_PTR`.
- **Commands that are not enabled.** Each call is recorded as an `UnsupportedCommand`
  (`common/layer_interface/commandsCustom.h`), which holds the name of the command. The
  recorder logs a warning once per name as well:
  `Unsupported OpenCL command, recorded by name only and not replayed: <name>`.

## Sharing with OpenGL

An application shares the buffers, textures, renderbuffers and sync objects of an OpenGL
context with an OpenCL context through `cl_khr_gl_sharing` and `cl_khr_gl_event`, on Windows
with WGL: it creates the OpenCL context with `CL_GL_CONTEXT_KHR` (the `HGLRC`) and
`CL_WGL_HDC_KHR` (the `HDC`). GITS records it with the OpenGL and the OpenCL interceptors
(`OpenGL32.dll` and `OpenCL.dll` next to the application, one `gits_config.yml`), from the start
of the application, into one stream that holds the commands of both APIs in the order the
application called them.

- **Objects of OpenGL.** The OpenGL backend gives its objects keys (`ContextHandleMapService`,
  `ObjectNameMapService` and `SyncHandleMapService` in `apis/OpenGL/common/services`). A stream
  holds the key of an object of OpenGL where an OpenCL command takes it: the OpenGL context
  among the context properties (`ContextPropertiesArgument::GlContextKey`), and the name or
  sync object a `clCreateFromGL*` or `clCreateEventFromGLsyncKHR` takes (`GlObjectArgument`;
  `codegen/gl_object_metadata.py`). A name is looked up in the share group of the OpenGL
  context of the OpenCL context. The trace prints such a key as `GL:O<key>`. The `HDC` is held
  as recorded, as the OpenGL backend holds it.
- **Contents.** The contents of a shared object are what the OpenGL commands of the stream
  make them; the OpenCL backend records none of them. A memory object created from an object
  of OpenGL is an OpenCL object as any other, which `clEnqueueAcquireGLObjects` and
  `clEnqueueReleaseGLObjects` take.
- **Player.** The player passes the OpenGL context and the `HDC` of the OpenGL replay
  (`HdcVirtualizationService`), and the names and sync objects the OpenGL replay created. A
  query of the properties of the context gives the trace the recorded `HDC` back.
- **Isolation.** The OpenGL backend resolves its keys and objects in the common
  `stream::CrossApiObjectRegistry` while it records or replays, which `glObjects.h` asks, so the
  OpenCL backend includes no header of the OpenGL backend; both have headers of the same names.
- **Refused.** The recorder stops with an error at a `clCreateContext` or
  `clCreateContextFromType` whose OpenGL context the OpenGL recorder did not record, and at a
  `clCreateFromGL*` or `clCreateEventFromGLsyncKHR` that succeeded with an object the OpenGL
  recorder did not record: the application was not recorded with the OpenGL interceptor from
  its start. A command that failed is recorded as it is. The player stops at a context whose
  OpenGL context the OpenGL replay did not create.
- **Known limits.** `clGetGLObjectInfo` reports the name of the OpenGL replay, which may differ
  from the recorded one. EGL, GLX and CGL are not recorded. The depth and multisample images
  of `cl_khr_gl_depth_images` and `cl_khr_gl_msaa_sharing` need nothing of their own.

## Sharing with Vulkan

An application imports Vulkan memory into OpenCL buffers and images (`cl_khr_external_memory`,
`cl_khr_external_memory_win32`) and shares semaphores in both directions (`cl_khr_semaphore`,
`cl_khr_external_semaphore`, `cl_khr_external_semaphore_win32`), by opaque NT or KMT Windows
handles. GITS records it with the Vulkan and the OpenCL interceptors (`vulkan-1.dll` and
`OpenCL.dll` next to the application, one `gits_config.yml`), from the start of the application,
into one stream.

- **Handles.** A handle means nothing outside the process that exported it. The recorders of
  all APIs keep the handles their commands exported in `stream::ExternalHandleService`
  (`common/stream`), and a stream holds the key of the command that exported a handle in place of
  the handle: the properties of a memory object or a semaphore (`PropertiesArgument::ExportKeys`)
  hold the latest export before the command, found by its key (`UpdateExportKeys`). The trace
  prints such a key as `handle[export=<key>]`. The player gives the command the handle the replay
  of that command exported, and stops if it exported none.
- **Exports of OpenCL.** `clGetSemaphoreHandleForTypeKHR` keeps the handle it exported with its
  key (`RecordExportedHandle`; `HANDLE_EXPORTS` in `codegen/generator_recorder.py` and
  `generator_player.py`), which `vkImportSemaphoreWin32HandleKHR` of the Vulkan backend records
  and replays. The service holds the semaphore as the owner of the export, qualified by its API
  (`stream::OpenCLObjectKind::Semaphore` in `crossApiObjects.h`), as the keys of the objects of
  each API count from 1, and removes the export at the last release of the semaphore. The
  stream holds whether the application passed memory for the handle and its size, not the
  handle (`ExportedHandleArgument`).
- **Contents.** The contents of shared memory are what the Vulkan commands of the stream make
  them; the OpenCL backend records none of them. A semaphore and a memory object made of Vulkan
  memory are OpenCL objects as any other, which `clEnqueueWaitSemaphoresKHR`,
  `clEnqueueSignalSemaphoresKHR`, `clEnqueueAcquireExternalMemObjectsKHR` and
  `clEnqueueReleaseExternalMemObjectsKHR` take.
- **Devices.** `CL_DEVICE_UUID_KHR`, `CL_DRIVER_UUID_KHR` and `CL_DEVICE_LUID_KHR` are held as
  data, so the trace shows those of the recording. An application chooses its Vulkan device by
  them, which the Vulkan replay chooses again by its own means: the stream replays on the GPU it
  was recorded on, with Vulkan and OpenCL on the same device.
- **Refused.** The recorder stops with an error at a command that succeeded with an opaque handle
  no recorded command exported, such as a handle Direct3D 12 shared or one exported before the
  recording started, and at one that succeeded with a handle of another kind (a name, a file
  descriptor, a Direct3D 12 fence; `PropertyValue::UnsupportedHandle` in `memProperties.h` and
  `semaphoreProperties.h`), which the property names. A null handle, and any handle of a command
  that failed, is recorded as 0.
- **Known limits.** The properties a query of `CL_SEMAPHORE_PROPERTIES_KHR` or
  `CL_MEM_PROPERTIES` returns are held as data, with the devices and the handles of the
  recording.

## Shared virtual memory and unified shared memory

Kernels may use memory by its address: shared virtual memory (SVM) that `clSVMAlloc` allocates,
and the unified shared memory (USM) of `cl_intel_unified_shared_memory`. The recorder keeps the
allocations that were made and not freed since (`SvmService`, `common/services/svmService.h`),
which tells an address in them from one in other memory of the host, and records what the host
wrote to the kinds it writes without a command (`UsmMemoryService`,
`recorder/usmMemoryService.cpp`).

- **Kinds.** The host reaches coarse-grained SVM (`clSVMAlloc` without
  `CL_MEM_SVM_FINE_GRAIN_BUFFER`) through maps and commands, and device USM
  (`clDeviceMemAllocINTEL`) through commands only, so the stream holds what it wrote in those
  commands. It writes host USM (`clHostMemAllocINTEL`), shared USM (`clSharedMemAllocINTEL`) and
  fine-grained buffer SVM (`clSVMAlloc` with `CL_MEM_SVM_FINE_GRAIN_BUFFER`) without a command
  or a map; the recorder keeps fine-grained buffer SVM as shared USM, with or without
  `CL_MEM_SVM_ATOMICS` (see Stops for atomics). Fine-grained system SVM, on a device that reports
  `CL_DEVICE_SVM_FINE_GRAIN_SYSTEM`, is any memory of the host, which the recorder refuses.
- **What the stream holds.** The allocations and the frees, with the addresses the driver
  returned; an allocation takes its place where the driver returned, after the free of memory at
  the same address that another thread made meanwhile, and so does `clMemBlockingFreeINTEL`. An
  address in such memory is held as the address (`SvmPointerArgument`), which the player passes
  at the same offset in the allocation of the replay. The memory of a read, a write or an image,
  the pattern of a fill, and the memory of `clEnqueueSVMMemcpy` and `clCreateBuffer` may be SVM
  or USM: the stream holds such an address as the address, and the bytes only of other memory of
  the host (`SvmOrHostPointerArgument`, `LocateAddress` in `recorder/include/hostMemoryCheck.h`).
  The unmap of coarse-grained SVM mapped for writing holds the region, as that of a buffer. What
  the host wrote to host, shared and fine-grained memory is in a `UsmMemoryUpdateCommand` before
  the command that reads it, and the events of the commands that may write such memory are in
  `UsmWriterEventCommand`s. What a device wrote is not in the stream: the device of the replay
  writes it again. The recorder takes the pages of a new host, shared or fine-grained allocation
  for zero pages without touching them, so that it commits or moves no memory the application
  does not use; the first capture point that reaches the allocation records the pages that are
  not zero, such as memory the driver gave out again. The player zeroes the pages of such an
  allocation that are not zero, so both start from the same contents; memory the driver zeroed
  is only read. Coarse-grained SVM and device USM are not filled. A capture point reads every
  page of the allocations it reaches, which commits them, so a recording needs the memory of
  those allocations. `OpenCL.Recorder.ZeroMemoryAfterCreation` and
  `OpenCL.Player.ZeroMemoryAfterCreation`, off by default, fill buffers, images, coarse-grained
  SVM and device USM created without data with zeros on a queue of their own right after their
  creation (`layers/memoryZeroing`). The fill is not in the stream and changes what the
  application or the replay runs; enabling both makes dumps of a recording and its replay
  comparable when the application reads memory it did not write.
- **Capture points.** While a stream is recorded, the recorder holds a hash of each page of 4096
  bytes of each host, shared and fine-grained allocation. Before the key of a command that reads
  such memory, it compares the pages the command reaches and records those that changed
  (`USM_CAPTURE_POINTS` in `codegen/generator_recorder.py`, `recorder/usmMemoryCapture.cpp`). A
  kernel reaches the allocations of its arguments (`clSetKernelArgMemPointerINTEL`,
  `clSetKernelArgSVMPointer`), those listed with `CL_KERNEL_EXEC_INFO_USM_PTRS_INTEL` or
  `CL_KERNEL_EXEC_INFO_SVM_PTRS`, and every host or every shared allocation, fine-grained SVM
  among the shared ones, when indirect access to them is set
  (`CL_KERNEL_EXEC_INFO_INDIRECT_HOST_ACCESS_INTEL`,
  `CL_KERNEL_EXEC_INFO_INDIRECT_SHARED_ACCESS_INTEL`). The memory of a read and a write, the
  pattern of a fill, the source of a copy, and the memory of a buffer or image created with
  `CL_MEM_COPY_HOST_PTR` are compared where the command reads them, as is memory that
  `clEnqueueMigrateMemINTEL` or `clEnqueueMemAdviseINTEL` may move. An unmap of fine-grained
  memory holds no data, as the next command that reads the memory compares it.
- **What a device wrote.** The recorder holds the event of each command that may write such
  memory, the application's or a marker it enqueues (`clEnqueueMarkerWithWaitList`). A
  comparison skips the allocations that a running command may write. The pages of an allocation
  are hashed again, without being recorded, once its commands ended: at a wait, such as
  `clFinish`, `clWaitForEvents`, a blocking command, `clMemBlockingFreeINTEL`, a query that finds
  an event complete or failed, one that gets the end of its command (`clGetEventProfilingInfo`),
  or when a comparison finds them ended. Querying a status is not a host synchronization point,
  so the recorder waits for a command it finds complete (`clWaitForEvents`) before it hashes the
  pages, except in a callback of the application, where OpenCL leaves a wait undefined: there it
  relies on the status and warns once. A wait
  that fails stops the recording, with the error, at the next command before which the recorder
  compares memory, if there is one. The recorder changes no protection of memory. A driver
  may move a shared allocation to a device when a command uses it, protect it from the host, and
  move it back in its handler of the fault when the host touches it. The recorder does not read
  memory the host cannot read, which would move it: the host cannot have written it since. A
  vectored continue handler, which runs after that of the driver and before the access that
  faulted, hashes the allocation again, so what the device wrote is not recorded.
- **Exact bytes the host wrote.** A page the host wrote may hold what a device wrote since the
  last comparison. With `OpenCL.Recorder.UsmHostWritesOnly`, on by default, the recorder also
  copies the pages that changed where it hashes them again, and in the handler of the fault; a
  comparison then records only the bytes that differ from the copy, so the replay keeps what its
  device wrote next to them; bytes that touch are merged. The recorder gives the driver a
  callback of its own for the application's callback of an event (`clSetEventCallback`), which
  copies the memory before it calls the application's, so what the host writes in the callback
  is told from what the device wrote on the same page. The recorder reads the memory without its
  lock, as a read may fault into the handler of a driver that waits for a thread that waits for
  the lock, and reads it again if another thread hashed it meanwhile. The copies cost time at
  the waits, about two to three times the hashing alone: measured for an allocation a kernel
  wrote whole, 10-16 ms instead of 4-5 ms for 64 MB and 75-130 ms instead of 30-35 ms for 512 MB
  of host memory on a UHD 770, and on a B580 165-215 ms instead of 95-175 ms for 512 MB of shared
  memory at the fault after the driver moved it back. The copies are kept in the memory of the
  process. With the option set to `false`, the recorder makes no copies and follows no callback:
  a page the host wrote is recorded whole, with what a device wrote to it, which the replay
  writes over the results of its own commands and can hide. A callback of an event may then also
  have written the memory when a command ended without a wait.
- **Writer events.** An update of memory that a command may have written holds the events of
  such commands, which the player waits for before it copies the update. Each event is in the
  stream as a `UsmWriterEventCommand` after its command, so that the player holds the same
  event, the application's or a marker, with a reference of its own: the application may release
  the event and the queue before the update, and the queue may get commands that wait for later
  commands of the stream. A later `UsmWriterEventCommand` releases the event once no update
  waits for it.
- **Addresses in memory.** An allocation has another address in the replay, and memory may hold
  addresses. Before the player writes data of the stream to SVM or USM, such as that of an
  update, an unmap or a copy from memory of the host, it replaces each 8-byte word, aligned in
  the allocation, whose value is an address in, or just after, an allocation of the stream that
  was not freed by the address in the replay (`SvmService::TranslateAddresses`); the info log
  says so once, and the debug log counts the words of each command. A word just after one
  allocation that is the start of another, which do not adjoin in the replay, is taken for the
  start, and a warning says so once. A word that changed and held
  or holds such an address is recorded whole, and memory allocated where earlier memory was
  makes the next comparison of each allocation record whole each aligned word that holds an
  address of it, also if it did not change: the player translated the word to the earlier
  memory, which had another address in the replay.
- **Addresses in values of kernel arguments.** A kernel follows an address in a value passed to
  `clSetKernelArg`, such as a struct that holds a pointer to USM, as one stored in memory. The
  player translates the words of such a value in the same way, with the same rules for a word
  just after one allocation that is the start of another and the same logs, aligned from the
  start of the value (`SvmService::TranslateValueAddresses`, `TranslateKernelArgAddresses` in
  `player/include/replayArguments.h`): a value at least 8 bytes wide that is not a memory object
  or a sampler, so a number of 8 bytes with the value of such an address too. A value of a
  `queue_t` argument, which the recorder does not tell from a number, is passed as recorded.
  The Dump plugin does not hash values of kernel arguments.
- **Translation off.** `OpenCL.Player.TranslateStoredSvmAddresses` set to `false` writes the data
  as recorded and passes the values of kernel arguments as recorded: addresses the application
  stored stay those of the recording, and kernels that follow them read memory that is not
  allocated or holds other data. Use it only for a stream whose data or arguments have numbers
  with the bytes of such addresses, which the player otherwise changes.
- **Stops.** When a stream is recorded, the recorder ends the application with an error that
  names the command, the reason and the option where one applies, as any failure of a wrapper
  does; the player reports such a stream as incomplete. Without a stream, for the trace and
  plugins only, a refused command gets a warning once and goes to the driver. The recording
  stops:
  - where a command reads memory of the host that is device USM it did not see allocated, which
    reading would crash the application; the driver of a platform without a device with the
    extension is not asked about the memory;
  - with `OpenCL.Recorder.UsmHostWritesOnly`, at `clHostMemAllocINTEL` or
    `clSharedMemAllocINTEL` on a device that lets the host write the memory while a kernel uses
    it (`CL_UNIFIED_SHARED_MEMORY_CONCURRENT_ACCESS_INTEL`), and at `clSVMAlloc` with
    `CL_MEM_SVM_FINE_GRAIN_BUFFER` and `CL_MEM_SVM_ATOMICS`: what the host writes while a kernel
    writes the memory cannot be told from what the kernel wrote. With the option set to `false`
    these get a warning once, and what the host writes while kernels run is not recorded;
  - with `OpenCL.Recorder.UsmHostWritesOnly`, where the copies would take more than half the
    physical memory, and where the handler of a fault cannot copy an allocation because another
    thread keeps the recorder busy; the error asks for a system with more memory. With the
    option set to `false`, where the handler cannot hash for that reason an allocation that
    commands the application waited for may have written;
  - where the recorder is to read shared memory through a device without
    `cl_khr_priority_hints`, as the driver moved it to the device or commands of another thread
    may use it: the recorder copies on a queue of low priority, for which the driver copies on a
    queue of compute rather than on a copy engine that its handler of faults may stop. The error
    asks for a system whose devices support the extension;
  - in a callback of the application, which the driver gets through one of the recorder
    (`recorder/include/applicationCallback.h`), such as that of an event, a build or a free of
    shared virtual memory, or in one the driver runs while the recorder reads shared memory
    through a device, where the recorder is to read shared memory through a device, as the driver
    moved it to a device or commands another thread enqueues meanwhile may use it: the read
    blocks, which OpenCL leaves undefined in a callback;
  - at a buffer or image created with `CL_MEM_USE_HOST_PTR` in host, shared or fine-grained
    memory, which commands write through the object and the host writes without one;
  - at the first command that uses a buffer or image created with `CL_MEM_USE_HOST_PTR` in
    other memory of the host, in a context where only some devices share memory with the host
    (`CL_DEVICE_HOST_UNIFIED_MEMORY`), if the host wrote the memory without a command since the
    object was created: the replay of the writes would show them to all devices. In a context
    whose devices all share memory with the host, what the host writes is recorded as writes to
    the object before each command that uses it (they block, except on an in-order queue while a
    user event of the application is not set), unless reading the object on a queue of the
    recorder shows that the driver works on a copy, as for an image or for memory it cannot use
    in place; the recording stops if the object has `CL_MEM_HOST_READ_ONLY` or
    `CL_MEM_HOST_NO_ACCESS`, which the writes would fail on in the replay. A device that does not
    share memory works on the copy the driver made at the creation, as the stream holds it (see
    `hostPtrMemoryCapture.h`). The writes hold whole pages, also with
    `OpenCL.Recorder.UsmHostWritesOnly`: kernels often write such memory whole, and copies of it
    would make each wait take several times as long. The recorder hashes the pages on all cores
    (`std::execution::par`), at the wait after each command that may write them and before each
    command that uses them: about 35 ms per GiB each on a UHD 770 system (i9-14900K);
  - where the driver refuses a marker that follows a command that may write such memory;
  - on a device that reports `CL_DEVICE_SVM_FINE_GRAIN_SYSTEM`, where the application sets
    `CL_KERNEL_EXEC_INFO_SVM_FINE_GRAIN_SYSTEM` to `CL_TRUE`, and where it passes an address in
    no allocation of `clSVMAlloc` or of USM to `clSetKernelArgSVMPointer`,
    `CL_KERNEL_EXEC_INFO_SVM_PTRS`, `clEnqueueSVMMemFill`, `clEnqueueSVMMap`,
    `clEnqueueSVMUnmap`, `clSetKernelArgMemPointerINTEL`, `clEnqueueMemsetINTEL` or
    `clEnqueueMemFillINTEL`: kernels may use any memory of the host, which the application
    writes without a command.

  The replay stops with an error where the driver refuses the reference to an event or the
  marker, where an update names an event the player does not hold, and where the wait for one
  fails, rather than copy what the host wrote over memory the device may still write.
- **Dump plugin.** A kernel argument in USM of any kind, and each address set with
  `CL_KERNEL_EXEC_INFO_USM_PTRS_INTEL`, is read as the whole allocation that holds it (`Type:
  DeviceUSM`, `HostUSM` or `SharedUSM`); its entry names the address the stream holds plus
  `Offset`, the position of the address in the allocation, and the addresses of
  `clSetKernelExecInfo` are `Arg: ExecInfo0`, `ExecInfo1`, and so on. So is a kernel argument in
  fine-grained buffer SVM, set with `clSetKernelArgSVMPointer`, and each such address set with
  `CL_KERNEL_EXEC_INFO_SVM_PTRS`, which is `Arg: SvmExecInfo0` and so on (`Type:
  FineGrainedSVM`). Coarse-grained SVM is not read, nor is a read of the application into SVM.
  The indirect access flags name no allocation, so a kernel that has only them reads nothing
  more. `clMemFreeINTEL`, `clMemBlockingFreeINTEL`, `clSVMFree`, `clEnqueueSVMFree`, and the
  player's writes of what the host wrote wait for the reads of the allocation with no limit, and
  warn every five seconds while they wait: the application frees or writes the memory once the
  launches that use it ended, or the driver waits for them. Before it hashes the bytes of a
  kernel argument, or of a read of a buffer, the player gives each aligned 8-byte word that is an
  address in SVM or USM of the replay, or at its end, the address of the stream, the inverse of
  what it does to the data it writes; `OpenCL.Player.TranslateStoredSvmAddresses` turns both
  off. A word just after one allocation of the replay that is the start of another, which do not
  adjoin in the stream, may be either address of the stream, so its entry is not compared: it
  says `Skipped: AmbiguousAddress`, and a warning names the first. The recorder hashes the bytes
  as they are.
- **Known limits.**
  - Indirect access without lists: a kernel that reaches an allocation only through an address
    stored in memory, with neither the lists of `clSetKernelExecInfo` nor the indirect access
    flags naming it, gets no comparison of that allocation before it. What the host wrote there
    since the last comparison is recorded before the next command that reaches the allocation,
    after the kernel, so the kernel of the replay reads older data. Kernels on a device with
    fine-grained system SVM that reach memory of the host only through stored addresses are not
    detected.
  - Writes through stored addresses: a kernel may write host or shared USM, or fine-grained
    buffer SVM, that neither its arguments nor the lists of `clSetKernelExecInfo` name, through
    an address stored in memory, with or without the indirect access flags. The recorder does
    not know that the kernel may write there, so a later comparison of the allocation can record
    what the kernel wrote as written by the application, or a part of it if the kernel still
    runs. The player then writes those bytes over the results of its own kernel, which can hide
    a wrong one. `OpenCL.Recorder.UsmHostWritesOnly` does not change this; an application that
    lists the allocation with `CL_KERNEL_EXEC_INFO_USM_PTRS_INTEL` or
    `CL_KERNEL_EXEC_INFO_SVM_PTRS` avoids it.
  - Concurrent access: on a device with concurrent access to host or shared USM, and for
    fine-grained SVM with atomics, the recording stops with the default option, and with the
    option set to `false` what the host writes while kernels run is not in the stream.
  - Fine-grained system SVM is not recorded.
  - An address is told from a number by its value only: a number with the bytes of an address
    is translated too, and an address stored otherwise, as an offset or in a word that is not
    aligned to 8 bytes, is not.
  - With `OpenCL.Recorder.UsmHostWritesOnly`, the copies must fit into half the physical memory
    of the recording system.
  - Streams of earlier formats: earlier builds of this backend stopped a recording at the
    commands of `cl_intel_unified_shared_memory`, later at host and shared USM and at
    fine-grained SVM, so their streams end there; a stream whose commands an earlier build laid
    out differently stops the replay with `The stream is damaged or was recorded by another
    version of GITS`. Record such applications again. Streams of the removed older OpenCL
    backend can only be replayed with an older GITS release.
- **Tests.** `[svmService]` checks allocations and address translation. `[replayArguments]`
  checks which kernel argument values are translated and `[platformChoice]` which platform
  each platform of a stream is replayed on. `[recorderServices]` checks the pages and bytes
  the host wrote, the reach of kernels, the writer events and the memory limit.
  `[recorderWrappers]` checks the refusal of `clSVMAlloc` with atomics. `[dump]` checks
  the reads performed by the Dump plugin.

## Trace

With `Common.Shared.Trace.Enabled`, the commands are written to a trace file, a line each:

```
23 T4660 clCreateContext([0x1084, O1, 0x0], 1, [O3], 0x7ff640cf0f80, 0x0, [CL_SUCCESS]) = O4
26 T4660 clCreateBuffer(O4, CL_MEM_READ_ONLY|CL_MEM_COPY_HOST_PTR, 1024, 0x18a8ef7e480 host data[count=1024], [CL_SUCCESS]) = O7
24 T4660 UnsupportedCommand("clCreateImage")
28 T4660 UsmWriterEventCommand(0, O7, O0)
31 T4660 BlockingCallReturnedCommand(27)
32 T4660 UsmMemoryUpdateCommand(0x1f0a0000, [28], [+0x0 data[count=4096], +0x3000 data[count=8192]])
33 T4660 UsmWriterEventCommand(28, O0, O0)
```

A line has the key of the command, the thread that made the call, the name of the command, its
arguments in the order of the members of the command class, and what it returned; the marker
of where a blocking call returned has the key of the call, and an update of unified shared
memory has the address of the allocation, the keys of the `UsmWriterEventCommand`s whose
events the player waits for first, and the offset and size of each region. A
`UsmWriterEventCommand` has the key of the one whose event it releases (0 when it holds an
event), the queue, and the event of the application (`O0` for a marker). An object
is printed as `O` and its key, as in the traces of Vulkan and DirectX (`O4`; `O0` for a null
handle), an array in brackets, text in quotes, the value of a pointer in hexadecimal, and the
contents of memory as the number of bytes only (`data[count=256]`). An argument of a type the
registry names values of is printed by name: an enumerant such as the name of a property a
query asks for (`CL_DEVICE_NAME`), `CL_TRUE` or `CL_FALSE`, and a set of flags as the names of
its bits joined with `|`, followed by the bits without a name in hexadecimal. The value a
command returns of type `cl_int`, and those it writes through `errcode_ret` and
`binary_status`, are printed as the names of the error codes (`CL_SUCCESS`,
`CL_INVALID_VALUE`). A value without a name stays a number, as do the lists of properties, the
values queries return and the members of structures. The generator takes the names from the
registry (`enum_names` in `codegen/generator_trace.py`): a block of enumerants named after a
type, a `<require>` whose comment is the name of a type, and the blocks of error codes.
`[printArguments]` checks how names and flags are printed.

The trace is written by the layer in `layers/trace`, as in the Vulkan and OpenGL backends, and
by the same code in the recorder and in the player: `TraceLayer` is generated
(`traceLayerAuto.h/.cpp`), `printArguments.h` prints the argument classes, and
`TraceLayerGroup` opens the files, which all backends share (`common/fastOutput`). An
argument is printed from what the stream holds of it, so the trace of a recorded call and the
trace of the same command played from the stream are the same line. The exception is the line
before the driver of a command that takes its place in the stream where it returned
(`WAITING_COMMANDS` in `codegen/generator_recorder.py`, `clMemBlockingFreeINTEL` and the
allocations of unified shared memory): the recorder writes it before the command has its key,
with the key 0. The options under
`Common.Shared.Trace` select the calls traced before the driver, after it or both, the way
the files are flushed, and timestamps; `Common.Player.OutputTracePath` names the directory.
Without it the files are written to the current directory, named after the stream by the
player and after the application by the recorder. The recorder also flushes the files when the
application exits.

Layers need no stream. When `Common.Recorder.Enabled` is off, the recorder still gives the
commands to the layers that are enabled: the trace, and the plugins named in
`Common.Recorder.Plugins` or `Common.Player.Plugins`. Otherwise it only forwards the calls. A
plugin is `plugin.dll` in `Plugins/OpenCL/<name>/` of the installation (sources in
`plugins/OpenCL/`), as in the OpenGL backend; the library of a plugin that is not named is
not opened. A plugin may run in a callback of the application, where OpenCL leaves a wait
undefined, so with a plugin that waits for commands (`Layer::WaitsForCommands`, as Dump with
`Kernels` or `Reads` set) the driver gets callbacks of the recorder in place of the application's
(`recorder/include/applicationCallback.h`), also when no stream is recorded.
The `Statistics` plugin counts the commands and writes them to `statistics.yml`:
the player when it exits, the recorder into the dump directory when the application exits.
The `Benchmark` plugin, which `Common.Recorder.Plugins` names by default, writes the CPU time
between kernel launches to `benchmark.csv` in the same way (see Checking a stream). The plugins are
described in the [OpenCL plugins](../../docs/documentation/OpenCL/Plugins.md) page.

## Player

`player/` is linked into the GITS player library. `playerLib/streamPlayer.cpp` registers
`OpenCLCommandFactory` for a stream recorded with OpenCL, beside the factories of the other
backends. The factory creates a runner for each command of the stream from its identifier
(`openCLCommandFactoryAuto.cpp`).

- **Runners.** `commandRunnersAuto.h/.cpp` has a runner for each enabled command. It decodes
  the command with the generated coders and gives it to the layers of the player
  (`PlayerManager`, `PlayerLayerManager`): the layer that reports failures of the replay and
  the trace layer, before the driver is called and after it returned, as the recorder does.
- **Execution.** With `Common.Player.Execute` set to `true`, the default, a runner calls the
  driver between the two through the dispatch table, as the Vulkan player does. The player
  opens the OpenCL library of the system, the ICD loader, by its full path (`OpenCL.dll` in
  the Windows system directory), as the interceptor does; it fails with an error that says
  so if there is none. `Common.Player.LibCL` names another library; one named without a
  directory is opened in the Windows system directory as well, so that an interceptor of
  GITS next to the player does not record the replay. What the driver returned takes the
  place of what the stream holds, so the trace after the driver shows the results of the
  replay: with the same driver it is the trace of the recording. With
  `Common.Player.Execute` set to `false` the player calls no driver and only decodes and
  traces the stream.
- **Arguments.** `codegen/generator_player.py` derives each runner from the same metadata as
  the recorder's wrapper. A runner passes the numbers of the stream and copies of what the
  command reads; for what the command writes it passes memory of its own, which holds the
  result of the replay afterwards (`replayArguments.h`). It does so for a command that failed
  when it was recorded as well, where the stream says the application passed a pointer, so
  that the command fails in the same way; what the driver wrote then is discarded. The
  strings of a program source are passed with their lengths, because the stream holds them
  without terminators. A memory object or sampler passed as the value of a kernel argument is
  passed as its handle in the player.
- **Skipped commands.** A layer of the player may set `Command::m_Skip` in its `Pre` hook on a
  command of `SKIPPABLE_COMMANDS` in `generator_player.py`, which has `clEnqueueNDRangeKernel`
  only. The runner then calls `EnqueueSkippedCommand` (`skippedCommand.h`) instead, which
  enqueues `clEnqueueMarkerWithWaitList` with the queue, the wait list and the event of the
  command, so that the commands that wait for the event, or follow the command in its queue,
  still run, and the event of the stream is the marker's. The marker waits only for the wait
  list of the command: without one, it waits for a user event that is already complete, as a
  marker without a wait list would also wait for all commands before it in an out-of-order
  queue. The recorder ignores the flag. The `LaunchOverride` plugin (`plugins/OpenCL/launchOverride`)
  skips the launches `SkipLaunches` selects, and gives those `WorkSizeLaunches` selects the
  work sizes `GlobalWorkSize` and `LocalWorkSize`, numbering launches as the `Dump` plugin does
  and logging each change; a subcapture of the replay holds the recorded launches:

  ```
  set GITS_PLUGIN_LAUNCHOVERRIDE_SKIPLAUNCHES=3-5
  gitsPlayer.exe --Common.Player.Plugins=[LaunchOverride] <stream directory>
  ```
- **Callbacks.** The player has none of the callbacks of the application: a command given one
  gets a function that does nothing. The pointer passed back to it (`user_data`) points to
  memory of the player where the application passed one and is null otherwise, so that a
  command that refuses such a pointer without a callback fails as it did.
  `clBuildProgram` gets no callback (`COMMANDS_WITHOUT_CALLBACK` in `generator_player.py`), so
  that the build completed when the command returns, as the commands after it in the stream
  expect; it gets the pointer only where the application passed it without a callback.
- **Headers.** The options of `clBuildProgram` and `clCompileProgram` may name directories
  with `-I` from which the compiler reads headers. The recorder copies the files in each of
  them and in the directories in it, also in those a link leads to, into the stream
  (`recorder/include/includeDirectories.h`), up to 4096 files or 64 MiB of a directory, of at
  most 16384 entries, directories included, that it looks through. It reads them again at
  each build and stores a copy in each build command, so a stream of an application that
  builds often with large include directories holds them each time. A directory that does not
  exist is held as an empty one, so that with `-I optional -I fallback` the replay does not
  read headers of an `optional` created since; a path to a file is kept. Only the files in
  those directories are copied: a header that a file includes with a path that leads out of them,
  such as `#include "../shared.h"` in a header of `-I project/include`, is not in the stream,
  so the replay needs the original file, and its build fails where the compiler does not find
  it from the directory the player wrote. The directories the options name keep their places
  among each other in the copies: those whose paths begin alike, with the same root or,
  relative ones, with as many `..`, are written to one directory, each at its
  path from the longest beginning they share. So a header of `-I include/sub` finds
  `../common.h` of `-I include`, and one of `-I project/a` finds `../b/bar.h` of
  `-I project/b` (`PlaceIncludeDirectories` in `common/layer_interface/buildOptions.h`); the
  paths are compared as the options have them, a relative one only with relative ones.
  A directory it cannot copy, because it has more, a file cannot be read or a link leads to a
  directory it is in, stops the recording with an error that names the directory and the
  reason; without a stream it is named in a warning once. The player writes the files of each
  group to a new directory under the directory for temporary files, passes options that
  name that one instead (`BuildOptionsArgument`), and removes its directories when it exits.
- **Changing build options.** The `BuildOptions` plugin (`plugins/OpenCL/buildOptions`)
  changes the options of `clBuildProgram`, `clCompileProgram` and `clLinkProgram` in its `Pre`
  hook, before the runner passes them to the driver: `Remove` takes options out, `Append`
  adds options after them, and `Replace` makes `Append` take their place. The `-I` options of
  the recording are kept in their order, so that the player still gives the nth of them the
  directory of the nth held in the stream. Each change is logged with the options before and
  after it. The stream, and a subcapture of the replay, keep the recorded options:

  ```
  set GITS_PLUGIN_BUILDOPTIONS_APPEND=-cl-opt-disable
  gitsPlayer.exe --Common.Player.Plugins=[BuildOptions] <stream directory>
  ```
- **Failures in the replay.** A command that fails in the replay with an error code other than
  the one it returned or wrote to `errcode_ret` when it was recorded is reported as an error,
  `<key> <name> failed in the replay with <code>; it returned <code> when the stream was
  recorded.`, and when the player exits as a summary with the count of such commands per name
  and the key of the first (`LogClErrorLayer`), as the `LogVkError` and `LogDxError` layers
  of the Vulkan and DirectX players report them. A command that fails as it did when it was
  recorded, as in a test of invalid arguments, is not reported. When such commands failed and
  the stream was played to its end, the player logs `<count> OpenCL command(s) failed in the
  replay; the player exits with a failure` after the summary and exits with a failure, so that
  a script sees that the replay differs from the recording. The exception that carries it is
  thrown from the handler of the exit of the OpenCL player, after the plugins wrote what they
  found; the handlers that subscribed to the exit after it run when the player publishes the
  exit for the second time. Without execution nothing is reported.
- **Builds.** A `clBuildProgram`, `clCompileProgram` or `clLinkProgram` whose result in the
  replay differs from the recorded one is reported as an error with the build log the driver
  has for each device of the program (`BUILD_COMMANDS` in `generator_player.py`), and with the
  include directories its options name whose files the stream does not hold.
- **Binaries.** A program binary is specific to the device and the driver that built it. The
  recorder keeps the hashes of the binaries `clGetProgramInfo` returned for
  `CL_PROGRAM_BINARIES` (`recorder/include/programBinaryService.h`); a binary passed to
  `clCreateProgramWithBinary` with the bytes of one of them names its program and its device
  in the stream (`ProgramBinariesArgument`): of devices with the same bytes, the one the new
  program passes it to, if the program has it. The player keeps the binaries the replay built
  at that query and passes them in the place of those that came from the program, so the
  stream replays on another device or driver (`PROGRAM_BINARY_COMMANDS` in
  `generator_player.py`). Any other binary, such as one the application loaded from a file, is
  passed as recorded. A query keeps the binary of each device it asked for; a build or a
  compilation of the program forgets those of earlier queries. The recorder keeps the hashes
  and the player the binaries until the process exits, also after the application released
  the program, since a later command may create a program from such a binary; a hash is a few
  bytes, a binary as large as the driver built it.
  A creation from binaries that fails where the recording succeeded stops the playback with an
  error that says whether the stream holds a binary of the recording's device or driver.
- **Objects.** An object of the stream has the handle of the object that the command which
  returned it returned in the player (`HandleMapService`, `SetHandle` and `GetHandle`). A
  command maps what it created or wrote; a command that takes an object no command returned
  throws, which ends the playback. Platforms are mapped by their place in what
  `clGetPlatformIDs` returned (`platformChoice.h`, `platformSelection.h`). A place the replay
  lacks is the first platform of the replay with a GPU device, as the legacy OpenCL player
  chose, or the last platform if none has one, with a warning that lists the platforms of
  the replay. The devices of a platform are those `clGetDeviceIDs` returns there, by their
  place; a place for which the replay returned no object gets a warning and no handle, so
  the commands that use it fail. The order of the platforms depends on the executable on
  Windows, so the same place may hold another GPU in the player than in the application;
  the player warns once per platform or device whose name (`CL_PLATFORM_NAME`,
  `CL_DEVICE_NAME`) the stream holds and differs in the replay. Another platform or device
  is used where the configuration selects it: with
  `OpenCL.Player.PlatformOverride`, every platform of the stream is the platform at `Index`
  among those of `Vendor`, as `DirectX.Player.AdapterOverride` selects an adapter; with
  `OpenCL.Player.DeviceOverride`, every device `clGetDeviceIDs` returned is the device at
  `Index` of its platform. The player stops with an error that lists what the replay has if
  there is no such platform or device.
- **Memory the driver uses later.** A runner and its command are destroyed once the stream
  reader ran them, but a non-blocking read or write uses its memory until it completed, and
  a buffer created with `CL_MEM_USE_HOST_PTR` uses its memory for as long as it exists. The
  runners of `clEnqueueReadBuffer`, `clEnqueueWriteBuffer`, `clCreateBuffer`, `clFinish` and
  `clWaitForEvents` are written by hand (`commandRunnersCustom.cpp`), and `HostMemoryService` keeps
  that memory until the driver is done with it: the memory of a command queue until a marker
  the player enqueues to it completed, at a `clFinish` of the queue (see Blocking calls) or
  after the application released its last reference to the queue; that of a buffer or an
  image until the driver deletes the object (`clSetMemObjectDestructorCallback`). The runners
  count the references as the recorder's wrappers do (`ReferenceCountService`). For the
  marker, the player holds a reference to a queue it keeps memory for until then, and asks
  whether the marker completed at the points at which the application waited for commands: a
  `clFinish`, a `clWaitForEvents` or a blocking command that succeeded, or a query that found
  an event complete. As asking is not a host synchronization point, the player waits for a
  completed marker before it frees the memory.
  The memory a read fills is the player's own; the stream does not hold what the
  application read.
- **Mapped buffers.** The driver of the replay maps a region at an address of its own. The
  runner of `clEnqueueMapBuffer` therefore keeps that address for the buffer and the
  recorded address (`HostMemoryService`), and the runner of `clEnqueueUnmapMemObject`
  passes it in place of the recorded one, after it copied what the stream holds of the
  region to it. The application waited for a map before it wrote to the region, and so does
  the replay, for a blocking map where the call returned (see Blocking calls). An unmap of an
  address the replay did not map passes a null pointer, so that it fails as it did. The rows
  and slices of a region of an image are copied one by one, as far apart as the pitches of
  the recorded map and those of the replay say.
- **Blocking calls.** The runner of a read, write, copy or map the application called blocking
  gives it to the driver without blocking, with the event the application asked for or one of
  its own, and leaves the command and the memory of the host it uses to `BlockingCallService`.
  At the `BlockingCallReturnedCommand` of the call, after the commands other threads made
  while it waited, the player waits for the event; then the layers get the command, with the
  memory a read filled, and the call counts as a point at which the application waited. The
  `Post` of a layer therefore comes after the `Pre` of the commands up to there. The runner of
  `clFinish` enqueues a marker to the queue at the call and flushes the queue, and waits for
  the marker at the `BlockingCallReturnedCommand` of the call, so that the replay waits for
  the commands the queue got before the call, as the application did.
  Most blocking calls are followed in the stream by their `BlockingCallReturnedCommand`
  directly, and a driver may copy a small blocking transfer on the CPU, at a fraction of the
  cost of one enqueued without blocking (about 1 against 100 microseconds on an integrated
  GPU). The runner of a blocking read, write, copy or map therefore defers its command until
  the next OpenCL command of the stream runs, and gives it to the driver blocking if that command is
  the `BlockingCallReturnedCommand` of the call, since nothing else runs while the call waits
  then, and without blocking otherwise. The order of the calls to the driver and to the layers
  stays the same.
- **Polled events.** An application may wait for a command by querying the status of its
  event (`CL_EVENT_COMMAND_EXECUTION_STATUS`) until it is complete. Before such a query the
  player waits until the event of the replay has the status the query found when it was
  recorded (`WAITING_QUERIES` in `generator_player.py`), for at most a minute; an event that
  ends otherwise, or does not get there in time, is reported as an error. A query of the end
  of a command (`CL_PROFILING_COMMAND_END` or `CL_PROFILING_COMMAND_COMPLETE` of
  `clGetEventProfilingInfo`), which the driver answers once the command completed, waits in
  the same way for the event to be complete where it succeeded when it was recorded. A query
  that found a command complete, or its end, is a point at which the application waited. The
  recorder records both where they returned, as it records `clWaitForEvents`, so that a
  command of another thread that the query found completed is before it in the stream.
- **Commands not replayed yet.** A command enabled for capture whose arguments the generated
  runners cannot pass is listed in `NOT_REPLAYED_COMMANDS` in `generator_player.py`, which is
  empty so far. With execution its runner throws an error that says so; without it the
  command is decoded and traced like the others.
- **Commands that are not enabled.** The runner of an `UnsupportedCommand` gives the marker to
  the layers and logs a warning once per name, as the OpenGL player does:
  `Replay skipped unsupported OpenCL command (degraded fidelity): <name>`.
- **Damaged streams.** The coders refuse a content type they do not know and a count that
  does not fit (see [Decoding](#commands-in-a-stream)); otherwise they take the stream at
  its word. The stream reader decodes commands on threads of its own, ahead of the thread
  that runs them, so a runner keeps the exception of a coder and throws it when the command
  is run (`CommandRunnerBase`), which ends the playback with an error that names the command.

## Driver functions without a wrapper

A driver can return a function for a name that no registry describes. The recorder has no wrapper
for it and cannot observe its calls. The two extension function lookups give such a function to
the application as the real library returned it, so the application behaves as it does without
GITS, and log a warning once per name that names the function and says that its calls will not
be observed. The same applies to the excluded commands. A lookup for no platform in particular
returns what the real library returned for that same lookup.

To have GITS observe such a function, describe it in the supplementary registry.

## Trying it out

Installing GITS places the interceptor, `OpenCL.dll`, in `Recorder/FilesToCopyOCL` and the layer,
`ClLayer_opencl_GITS_recorder.dll`, in `Recorder/OpenCLLayer`, each with a default
`gits_config.yml`. Use one of them:

- **Interceptor.** Copy both files of `Recorder/FilesToCopyOCL` next to the executable of the
  application.
- **Layer.** Set the environment variable `OPENCL_LAYERS` to the full path of the layer library
  before the application starts. Installing GITS does not register the layer.

The [OpenCL overview](../../docs/documentation/OpenCL/Overview.md) has the details. The log,
`gits_<process id>.log`, is written next to the configuration file and says through which of the
two the calls arrive. Every intercepted call is logged at the `TRACE` level, which
`Common.Shared.LogLevel` in `gits_config.yml` selects.

To replay a stream and trace it, and to see what a stream holds without a driver:

```
gitsPlayer.exe --Common.Shared.Trace.Enabled <stream directory>
gitsPlayer.exe --Common.Player.Execute.Value=0 --Common.Shared.Trace.Enabled <stream directory>
```

## Checking a stream

- **The commands.** Record with `Common.Shared.Trace.Enabled`, then replay the stream with
  `--Common.Player.Execute.Value=0` and the trace on. The two traces are the same lines (see
  Trace), so a difference after sorting by the key of the command and dropping timestamps
  means a coder lost something. A replay with `Execute` on and the driver that recorded gives
  the same lines again, with what the driver returned.
- **What is missing.** `Common.Player.Plugins=[Statistics]` writes `statistics.yml`; the
  `UnsupportedCommand` entry counts the commands the stream holds by their name only. The
  markers of where blocking calls returned are not counted.
- **The data.** The `Dump` plugin (`plugins/OpenCL/dump`) writes a hash of the contents of
  memory, in the recorder and in the player, so that the two files can be compared:

  ```
  Common.Recorder.Plugins=[Dump]  Common.Player.Plugins=[Dump]
  ```

  

  The options are in the `config.yml` of the plugin (`Plugins/OpenCL/dump`) and can be
  overridden for one run with `GITS_PLUGIN_DUMP_<OPTION>` (see
  [Plugins](../../docs/documentation/Plugins.md#environment-overrides)). The recorder and the
  player read the same file, so give them different outputs, for example
  `GITS_PLUGIN_DUMP_OUTPUT=replayed.yml` in the shell of the replay only. A relative `Output` is
  relative to the working directory of the process.

  One line is appended for each memory object that is an argument of a kernel after the launches
  `Kernels` selects (`-` none, `+` all, or a range such as `1-7,14`), and for each blocking read
  of a buffer, an image or a rectangle of a buffer, and each blocking map of a buffer or an image
  for reading (`CL_MAP_READ`), when `Reads` is on. Launch N is the N-th call
  of `clEnqueueNDRangeKernel`, failed ones included, so that a recording and its replay number
  the launches alike when one fails in only one of them; only launches that succeeded are read.
  `clEnqueueTask` is neither numbered nor read. The plugin does not wait for a launch, which may
  wait for the application, such as for a user event: it enqueues reads that do not block, which
  wait for the event of the launch or for a marker after it, and writes the entries once the reads
  completed, which it checks after each command. At the exit, it flushes the queues that the
  application did not release and waits up to five seconds; the entries of the launches whose
  reads did not complete by then say `Skipped: NotCompleteAtExit`.

  On an out-of-order queue, a barrier after the reads keeps the later commands from changing the
  objects first, and makes them wait for the launch. A launch there is dumped only when the
  application asks for its event and it waits for no events, so that the later commands do not
  wait for events that the application completes later; the entries of the others say
  `Skipped: OutOfOrderNoEvent` or `Skipped: OutOfOrderWaitList`, and their number is logged at the
  exit. A kernel that, while it runs, waits for a later command or for the host that waits for
  one, such as a consumer that waits through atomics in fine-grained shared virtual memory for a
  producer enqueued after it, still makes the application wait forever when its launch on an
  out-of-order queue is dumped: leave such launches out of `Kernels`.

  The application may free the memory of an object created with `CL_MEM_USE_HOST_PTR` once it
  released the object and the launches that use it ended, while a read of the plugin still reads
  that memory. So the last release waits for the reads after the launches that ended, which wait
  for nothing else, with no limit, and warns every five seconds while it waits. The reads after a
  launch that did not end, such as one that waits for a user event, are waited for where the
  application learns that commands ended: after `clFinish`, `clWaitForEvents`, a blocking enqueue,
  `clMemBlockingFreeINTEL`, and a query of the status or the profiling of an event. The plugin keeps
  the object until the reads complete, because a driver has been seen to crash when such an object
  is destroyed while a read of it waits; the player, which keeps the memory of the object until the
  driver deleted it, does not wait. The plugin cannot wait in an event callback, which may free the
  memory too: the recorder stops with an error when the application releases such an object before a
  launch ended while an event callback may still run, sets a callback before the reads complete, or
  releases the object in a callback that the driver runs while the plugin checks its reads. Leave
  such launches out of `Kernels`. An object that does not fit in `MaxPendingBytes` (1 GiB by
  default) beside the reads that did not complete yet, or whose status query or wait failed, is
  not read, and its entry says `Skipped: MemoryLimit`; while no bytes are held, an object is read
  whatever its size. The recorder signals the exit only on Windows, so elsewhere the entries of the
  last launches may be missing.
  `OmitReadOnly` leaves out objects created with `CL_MEM_READ_ONLY`; `RawData` writes the bytes next
  to the file.
  Arguments in shared virtual memory and unified shared memory are read as
  [SVM and USM](#shared-virtual-memory-and-unified-shared-memory) describes.
  The plugin waits for a read it finds complete before it uses the data, as a status is not a
  host synchronization point. It cannot wait in a callback of the application, so it leaves the
  completed reads to a later command outside of callbacks; until then they count against
  `MaxPendingBytes`. Where it cannot leave them, as the application unmaps the region, frees the
  memory or releases the object with host memory that they read, the data relies on the status
  alone.
  Entries are matched by the keys of the commands and objects, which a recording and its replay
  share. The plugin needs no stream, and works with `Common.Recorder.Enabled` off.

  

  Limits: a read that does not block is not recorded, because its memory is not filled when
  the command returns; nor is a read into shared virtual memory; mapped regions are not
  recorded; memory the application never
  initialised can differ between runs; results of floating-point kernels can differ between
  drivers, so compare on the driver that recorded.
- **The time.** The `Benchmark` plugin (`plugins/OpenCL/benchmark`) measures CPU time, as the
  Benchmark plugins of the other APIs do, and changes no command. Its time of a kernel launch
  runs from the return of the enqueue before it, and for launch 1 from the start of the first
  command, to the return of its own; launches are numbered as the `Dump` plugin numbers them.
  It writes `Launch#,Time[sec]` to `Output` (`benchmark.csv`), logs the launch rate after
  `WarmupLaunches` launches and the time from the start of the first command to the end of the
  last. The recorder writes into the dump directory, the player into the working directory,
  when the process exits:

  ```
  gitsPlayer.exe --Common.Player.Plugins=[Benchmark] <stream directory>
  ```

  It does not measure GPU time: event profiling needs `CL_QUEUE_PROFILING_ENABLE` on the
  command queues and events the application did not ask for, which changes the replay.

## Not implemented yet

- Recording the arguments of the commands that are not enabled; the summary of the generator
  counts them. A stream holds such a command by its name only.
- Telling when an object ceases to exist whose creation the recorder did not observe, because
  the command that created it is not enabled. The references to such an object are not
  counted, and its key stays with its handle until an enabled command creates an object of
  the same type there. Another object of that type which a command that is not enabled
  creates at the address is recorded with the key of the earlier one. Enabling the commands
  that create objects closes this.
- The commands that the streams of all APIs share, such as the start and the end of the
  initialisation: the recorder writes none of them.
- Sharing with other APIs than OpenGL through WGL: a context created with a property that
  shares an object of EGL, GLX, CGL, Direct3D, DXVA or VA-API with it
  (`INTEROP_CONTEXT_PROPERTIES` in `contextProperties.h`), and one that shares an OpenGL context
  in a build without OpenGL (`WITH_OPENGL`). When a stream is recorded, the recorder stops at
  the command that creates it with an error that names the property; the player stops there
  too, for a stream recorded before. Without a stream the command is captured for the trace
  and plugins, with a warning once. See [Sharing with OpenGL](#sharing-with-opengl).
- CCode.
- Subcapture of ranges that start after a semaphore exported its payload to another API; see the
  [OpenCL subcapture](../../docs/documentation/OpenCL/Subcapture.md).
- Names in a trace for the values of lists of properties, of what queries return and of the
  members of structures, which are printed as numbers.
- A configurable path of the real OpenCL library in the recorder, which always opens the
  `OpenCL.dll` of the Windows system directory.
- Closing the stream before the process exits. The recorder stays loaded until the process
  ends.
- Registration of the layer when GITS is installed.
- Platforms other than Windows x64.
- Fine-grained system shared virtual memory, host writes made while kernels run on memory
  with concurrent access, and telling an address in memory from a number (see
  [SVM and USM](#shared-virtual-memory-and-unified-shared-memory), Known limits).
