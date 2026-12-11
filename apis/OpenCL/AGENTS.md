# Guide for AI Agents - OpenCL Backend

Read the [README](README.md) first. It describes the layout of the backend, the path of a call,
the code generation and its inputs, and what is not implemented yet.

## Status

The backend is work in progress: it intercepts, logs and forwards OpenCL calls and records
nothing. There is no stream format for OpenCL yet, so there is no stream compatibility to
preserve.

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
- A call goes to the function of the driver that owns the object it is called with. Never fall
  back to the function of another driver; a call that selects no driver fails with an OpenCL
  error and a warning.
- An extension function the recorder has a wrapper for reaches the application as that wrapper,
  never as the real function. One without a wrapper is passed through unmodified with a warning,
  once per name, that GITS will not observe calls to it. Do not hide such a function from the
  application.
- A failure inside a wrapper is logged and ends the process. Wrappers do not let exceptions
  reach the application.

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
  stops for a command that no route covers; give it a rule instead of a default.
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
  changes them; keep the class, its coders and `OpenCL_command_coders_test` in step. A handle
  never goes into a stream as an address, only as the key of its object.
- Run the generator tests in `codegen/tests` after changing the generator, the templates or a
  registry, and add a test for what changed. Run `OpenCL_command_coders_test` after changing
  an argument class, a coder or the members of a command.



## Comments

Use ordinary `TODO:` comments for concrete temporary or deferred code. Include the action and its
trigger; do not use TODOs as a second command-support list.
