# Guide for AI Agents - OpenCL Backend

Read the [README](README.md) first. It describes the layout of the backend, the path of a call,
the code generation and its inputs, and what is not implemented yet.

## Status

The backend is work in progress: it intercepts and forwards OpenCL calls and records them into
a stream. The player decodes a stream, traces its commands and gives them to the OpenCL driver
again. The layout of the commands in a stream may still change.

## Behavioral contracts

- The recorder owns the dispatch table, the routing by driver, the wrappers, the handling of the
  extension function lookups, logging and configuration. The interceptor and the layer own only
  the way calls enter: their exports, loading the recorder, and the source of real functions
  they give the recorder at run time.
- The interceptor and the layer do not link the dispatch table, call real functions, initialize
  logging or decide which pointer an application gets for an extension function. Add such logic
  to the recorder, where it does not depend on how the calls came in. Each of the two loads
  the recorder itself, with the functions of `recorder/include/recorderLoader.h`, and compiles
  the loader of the recorder library into its own library; the folders under `common/` hold
  what the recorder shares with a player.
- The recorder finds real functions only through the lookup the interceptor or the layer gave it
  and through the functions the extension function lookups return. It does not open the OpenCL
  library or assume that real functions are exports of a library.
- A call reaches one recorder, once. The recorder forwards to the first source of real
  functions it is given and tells a later caller, with a logged warning, that another source
  is in use. A layer that is told so gives the ICD loader a table without functions, because
  the calls it receives may have been through the recorder already; an interceptor that is
  told so forwards its calls to the recorder, because they come from the application. Do not
  make the layer forward calls in that case, and do not make either one forward calls to a
  recorder that refused it.
- The interface in `recorder/include/recorderInterface.h` crosses a library boundary. Its
  functions do not throw and report failure through their return values.
- The interceptor loads the recorder on the first OpenCL call, and the layer when the ICD loader
  initializes it; neither does when it is loaded itself. The recorder, the library that loaded
  it and, for the layer, the ICD loader are never unloaded: applications keep the wrappers the
  recorder returned, and the recorder keeps calling the functions it was given.
- The layer forwards the entries of the ICD dispatch table that the loader and the layer both
  have. It returns null for the others, which makes the loader call its own function, and logs
  a warning for entries only the loader has. It does not guess at entries it was not built
  with.
- The members of the ICD dispatch table are taken from `CL/cl_icd.h` by the compiler, through
  the generated `layer/layerDispatchAuto.h`. Do not list them by hand or by position.
- Every intercepted command forwards to its real function, whether or not it is enabled for
  capture. `Command.enabled`, derived in `codegen/command_support.py` from the capture metadata,
  is the only capture gate.
- A stream has every call of the application, in the order of the calls. A wrapper reserves
  the command key before it calls the driver and records the command after the driver
  returned; every reserved key is recorded. A command that waits (`WAITING_COMMANDS` in
  `codegen/generator_recorder.py`) reserves it when the driver returned. A blocking call of an
  enqueue keeps the key of its call, so that its queue gets the commands in the order of the
  stream, and is followed by a `BlockingCallReturnedCommand` where it returned, at which the
  player waits for the command it enqueued without blocking. `clFinish` does the same
  (`QUEUE_WAITS`); the player waits there for a marker it enqueued at the call. A call of a
  command that is not enabled is recorded as an `UnsupportedCommand` with a warning once per
  name. Do not drop such a call from the stream, and do not record guessed arguments for it.
- What the host wrote to host or shared memory of unified shared memory is recorded as a
  `UsmMemoryUpdateCommand` before the key of the command that reads it (`USM_CAPTURE_POINTS`).
  A command that reads such memory needs a capture point. The recorder does not change the
  protection of memory the driver allocated, and does not wait for queues the application did
  not wait for. An update the player waits for commands before names their events, which GITS
  holds in both the recorder and the player (`UsmWriterEventCommand`); the application may
  release its events and queues before the update, so never name those.
- The wrapper of an enabled command copies what the command reads before it calls the driver
  and what the command wrote after the driver returned. It captures the output of a failed
  command only where the OpenCL specification defines it: the error code and the returned
  object. Of any other output of a failed command it captures only whether the application
  passed a pointer for it (`Capture(pointer, 0)`). It calls the driver with the arguments of
  the application; the one exception is a null pointer for the count of an array the
  application asked for, which the wrapper replaces with its own to learn how much the
  driver wrote.
- An object goes into a stream by its key only. A command that creates an object gives it a
  new key (`UpdateOutputHandle`), every other command looks the key up (`UpdateHandle`).
  State which of the two a command does in `codegen/handle_metadata.py`. A command that
  releases an object does not start to map a handle the recorder does not know
  (`UpdateReleasedHandle`).
- Give a value that may or may not be an object, such as the value of a kernel argument, a
  new key only after the driver accepted the command. Do not guess what such a value is from
  the name of a type; ask the driver, and where it has no answer, say so in a warning.
- The mapping between handles and keys is `HandleMapService` in `common/services/`, as in the
  Vulkan backend; keys come from `CaptureManager::CreateHandleKey()`. Do not keep handles or
  keys anywhere else.
- Without recording, objects other than contexts and semaphores get keys only if an enabled
  layer reads them (`CaptureManager::MapsHandles`). A layer returns false from
  `UsesHandleKeys()` only if it reads neither the key of an object nor what the recorder
  derives from keys, such as the content of a kernel argument value; the key of a command is
  always set. Code outside the layers that runs without recording reads keys only through
  `AlwaysMappedKey`, which compiles only for the types `ALWAYS_HAS_KEYS` names.
- A layer of a plugin that calls `clWaitForEvents` returns true from `WaitsForCommands()`.
  Without recording, only then the recorder follows the callbacks of the application, where
  the plugin must not wait.
- The mapping of a handle is removed when the application released the last reference to its
  object (`RetainHandle`, `ReleaseHandle`), after the command was given to the layers. Only
  objects whose creation the recorder observed are counted. Remove a mapping only for the key
  of the object that ended (`RemoveHandle(handle, key)`): the driver may have given the
  address to a new object already.
- A wrapper holds no lock while it calls the driver. A driver may call a callback of the
  application during a command, and the callback may call OpenCL commands.
- A call goes to the function of the driver that owns the object it is called with. Never fall
  back to the function of another driver; a call that selects no driver fails with an OpenCL
  error and a warning.
- An extension function the recorder has a wrapper for reaches the application as that wrapper,
  never as the real function. One without a wrapper is passed through unmodified with a warning,
  once per name, that GITS will not observe calls to it. Do not hide such a function from the
  application.
- A failure inside a wrapper is logged and ends the process. Wrappers do not let exceptions
  reach the application.
- The recorder and the player trace a command with the same code, the layer in
  `layers/trace`. Print an argument only from what a stream holds of it, never a handle or
  anything else that differs between the process that recorded and the one that plays, so
  that both write the same line. Only the line the recorder writes before the driver of a
  command that takes its key where it returned has the key 0 (see Trace in `README.md`).
- The stream reader decodes on threads of its own, where nothing can be reported: a runner
  keeps an exception of a decoder and throws it when it is run (`CommandRunnerBase`).
- With `Common.Player.Execute`, a runner calls the driver with the arguments of the stream
  between the layers before and after the driver, and what the driver returned takes the place
  of what the stream holds. Without it, a runner calls no driver. The player opens the OpenCL
  library `Common.Player.LibCL` names by its full path, taking a name without a directory
  from the system directory, never a library by name, and fails if there is none.
- An object of the stream is the object the command that returned it returned in the replay
  (`HandleMapService`). Platforms and devices are mapped by their place in what the commands
  returned. The one exception is a platform in a place the replay lacks, which is the first
  platform with a GPU device, or the last platform without one, with a warning
  (`platformChoice.h`). Do not map any other object of the stream onto another object when
  the replay has none in its place, and do not pass a null handle in place of an object that
  has no handle: the command that takes it throws. Another platform or device is used only
  where `OpenCL.Player.PlatformOverride` or `OpenCL.Player.DeviceOverride` selects it
  (`platformSelection.h`), which comes before the place; a selection the replay cannot
  satisfy throws.
- A command the player cannot give to a driver throws when the player executes commands
  (`NOT_REPLAYED_COMMANDS`). Do not skip it, and do not make a run that skipped commands look
  like a replay.
- A command the player gives a callback to must leave nothing to complete after it returned
  that the commands after it in the stream use. Give a command that would no callback
  (`COMMANDS_WITHOUT_CALLBACK`), as `clBuildProgram`, so that it completes before it returns.
- Memory the driver uses after the command it was given to returned belongs to
  `HostMemoryService`, not to a runner: the stream reader destroys a runner after it ran it.
  It is freed with the last reference of the application to its object, which the runners
  count as the recorder's wrappers do (`ReferenceCountService` in `common/services/`).
- A runner passes memory for an output wherever the stream says the application passed a
  pointer, also for a command that failed when it was recorded, so that the command fails in
  the same way. It discards what the driver wrote then (`DiscardOutput`): the stream holds
  nothing of it.

## Code generation

- Generate from the registry on every run. Do not check in a list of commands, types or constants
  transcribed from `cl.xml` or from the OpenCL headers.
- Do not edit files ending in `Auto`. Change the Mako template or the Python generator in
  `codegen/`. When generating a piece of code would contort the generator, write that piece by
  hand in a `Custom` file and exclude it from generation by name.
- A driver function that `cl.xml` lacks is added through a supplementary registry, never by a
  hand-written declaration. A supplementary registry may not redefine anything `cl.xml` defines.
- Only publicly documented functions go into `codegen/supplementary_cl.xml`.
- Excluding a command, routing it in another way than by its first object, and writing its
  wrapper by hand are each stated in one place with the reason: `command_exclusion.py`,
  `command_routing.py` and `CUSTOM_WRAPPER_COMMANDS` in `generator_recorder.py`. The generator
  stops for a command that no route covers; give it a rule instead of a default. Likewise for
  the player: a runner written by hand is listed in `CUSTOM_RUNNER_COMMANDS` and a command
  that is not replayed in `NOT_REPLAYED_COMMANDS`, one given no callback in
  `COMMANDS_WITHOUT_CALLBACK`, all in `generator_player.py`, and the generator stops for an
  argument the generated runners cannot pass.
- A wrapper written by hand records its call like a generated one: a marker while its command
  is not enabled, the command class with every member filled once it is. List a command
  whose hand-written wrapper uses its command class in `CUSTOM_WRAPPERS_OF_ENABLED_COMMANDS`.
- The entry points of the layer are written by hand and named in `LAYER_ENTRY_POINTS` in
  `generator_cl_layer.py`. The generator stops if they are not exactly the commands of
  `cl_loader_layers`.
- Enable a command by describing its parameters in `pointer_metadata.py`, `handle_metadata.py`
  and `info_query_metadata.py`, never by listing its name. The metadata states facts of the
  OpenCL specification: do not guess a length, a direction or what a command does with an
  object. A command with a parameter nobody described stays not enabled.
- `codegen/command_ids.json` holds the numbers that identify commands in a stream. The
  generator appends to it; do not edit, reorder or remove its entries.
- The classes in `common/layer_interface/arguments.h` and their coders in `argumentCoders.h`
  define the bytes of a stream. Changing the members of a command or the layout of an argument
  changes them; keep the class, its coders, its printer in `layers/trace/printArguments.h`
  and `OpenCL_command_coders_test` in step. A handle never goes into a stream as an address,
  only as the key of its object.
- A number whose type is as wide as a pointer (`size_t`, `intptr_t`, `uintptr_t` and the types
  declared from them) takes 64 bits in a stream. `STREAM_TYPES` in
  `codegen/command_support.py` sees to it for generated members; a coder written by hand
  widens such a number itself. Never write one, or a struct that contains one, at the width
  it has in the process. A value of an information query that the OpenCL specification types
  that way belongs in `codegen/info_query_metadata.py`.
- A decoder takes the stream at its word, as the decoders of Vulkan and OpenGL do. It checks
  only what would make it write outside its own data: a content type it does not know, and a
  count whose size in bytes does not fit.
- Run the generator tests in `codegen/tests` after changing the generator, the templates or a
  registry, and add a test for what changed. Run `OpenCL_command_coders_test` after changing
  an argument class, a coder or the members of a command, and
  `OpenCL_handle_map_service_test` and `OpenCL_recorder_services_test` after changing the
  services or what the wrappers do with handles.



## Comments

Use ordinary `TODO:` comments for concrete temporary or deferred code. Include the action and its
trigger; do not use TODOs as a second command-support list.
