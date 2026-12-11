---
icon: octicons/cpu-24
title: Subcapture
---

# Subcapture (OpenCL)

Subcapture trims a stream with OpenCL commands only down to a range of kernel launches, and a
stream that OpenCL shares with OpenGL or Vulkan down to a range of frames of that API or a range
of kernel launches. It produces a new stream that holds the state the range starts with, the commands of the range,
and what completes their work, so that it replays the launches of the range as the full stream
does. The trimming happens while `gitsPlayer.exe` replays the full stream, driven by the shared
`Common.Player.Subcapture` options, as for [Vulkan](../Vulkan/Subcapture.md).

## Options

- `Common.Player.Subcapture.Enabled` switches subcapture on.
- `Common.Player.Subcapture.OpenCL.Launches` is a range of launches: a launch (`5`) or an
  inclusive range (`3-6`). Launch *N* is the *N*-th `clEnqueueNDRangeKernel` of the
  stream, across all queues and threads, as the `Dump` plugin numbers them; `clEnqueueTask` is
  not a launch, and a range holds it with the other commands. A stream with OpenCL only has no
  frames, so `Common.Player.Subcapture.Frames` stays empty.
- `Common.Player.Subcapture.Frames` is a range of a stream shared with OpenGL or Vulkan, in
  the frames of that API (see [Streams shared with OpenGL or Vulkan](#streams-shared-with-opengl-or-vulkan)).
  Such a stream takes either `Frames` or `Launches`, not both.
- `Common.Player.SubcapturePath` is the directory of the new stream; `%r%` in it is
  `launches-<range>`, or `frames-<range>` for a range of frames.
- `Common.Player.Subcapture.CompressionType` is the compression of the new stream.
- `Common.Player.Subcapture.Optimize`, on by default, decides how many runs a range takes (below).

``` bat
gitsPlayer.exe --Common.Player.Subcapture.Enabled --Common.Player.Subcapture.OpenCL.Launches 3-6 <stream directory>
```

## Runs

- **A range from launch 1** needs no state restore: the new stream holds the commands of the
  stream from its start to the last launch of the range. One run records it.
- **A later range with `Optimize` off** takes one run, which restores the contents of every
  memory object the application holds. Turn `Optimize` off in `gits_config.yml` or with
  `--Common.Player.Subcapture.Optimize.Value 0`.
- **A later range with `Optimize` on** takes two runs with the same options. The first, the
  analysis pass, writes no stream; it replays the stream up to the end of the range and writes
  the objects the range uses to `<stream directory name>_launches-<range>_analysis.yml` in the
  current directory, and logs `SUBCAPTURE ANALYSIS. RUN AGAIN FOR SUBCAPTURE RECORDING.` The
  second finds the file and records the new stream, restoring the contents of only the memory
  objects the range uses, and of every allocation of SVM and USM, since a kernel may follow
  any address it finds. Both create every object the application holds, so every object the
  range names exists. Remove the file to analyze the stream again.

## What the new stream holds

1. The state the range starts with, between the markers of a state restore. The player first
   waits for every queue to finish the work the stream gave it. It writes again the commands
   that created the objects the application holds and those that gave them their state, as the
   stream holds them and with the keys of the stream: platforms and devices, contexts, queues,
   samplers, buffers and sub-buffers, images, programs with their builds, kernels with their
   last arguments and exec infos, user events with the status the application set, if any,
   semaphores with the exports of their payloads, and the allocations of SVM and USM that were not freed, so that each gets the address of the
   stream in the replay. Objects the application released that one it holds needs, such as the
   program of a kernel, are created and released at the end of the restore. Then come the
   references of the objects, the events of commands enqueued before the range (markers on
   their queue, or completed user events if the queue was released), the contents of the
   buffers and images and of every allocation, read back from the driver of the replay (an
   image of a buffer or of another image with the object it is made of), and the regions of
   memory objects and of SVM the application had mapped, mapped again so that the unmaps of the
   range find them. A binary semaphore whose payload is signaled is signaled again, on the
   queue that last signaled it if the application still holds it; a payload that a semaphore
   imported from an export of another one is signaled once, through the exporting one.

   The addresses of SVM and USM that the contents of buffers and allocations hold, such as
   those of linked nodes, are written as the stream has them; the player of the new stream
   gives them the addresses of its own replay, as it does for what the full stream writes to
   such memory (`OpenCL.Player.TranslateStoredSvmAddresses`). A word is taken for an address by
   its value alone. Buffer contents are in a `BufferContentsCommand`, which the player writes
   through a buffer of its own, so that a buffer the host may not write gets them too.
2. The commands of the stream from the first launch of the range to its last, as the stream
   holds them.
3. The returns of blocking calls that had not returned at the last launch, `CL_COMPLETE` for
   the user events that commands of the range wait for and whose status the application sets
   only after the range, and a `clFinish` of every queue.

Launch *k* of the new stream is launch *N-1+k* of the full stream, and the objects have the keys
of the full stream. To compare, replay the full stream with the `Dump` plugin (`Kernels` set to
the range) and the new stream with `Kernels` set to `+`; the entries are those of the range,
with launches counted from 1.

## Streams shared with OpenGL or Vulkan

A stream recorded with the OpenCL recorder and that of OpenGL or Vulkan is cut by the frames of
the other API: `Common.Player.Subcapture.Frames` is the range, and the subcaptures of the APIs
restore their state together, in one state restore that the new stream starts with. It takes
two runs with the same options, whatever `Optimize` is: the first is the analysis pass of
every API of the stream, and writes `<stream directory name>_frames-<range>_<api>_analysis.yml`
for each in the current directory. The OpenCL commands between the end of the frame before the
range and the end of its last frame belong to the range.

- **Memory objects made of OpenGL buffers, textures and renderbuffers** are created again by
  their commands, after the OpenGL state restore created the OpenGL objects. OpenCL tells OpenGL
  that it needs them, so OpenGL restores their contents also when `Optimize` leaves out the
  objects OpenGL itself uses; OpenCL does not restore the contents of shared objects. The
  analysis file of OpenCL lists the OpenGL objects that the range first makes OpenCL objects of,
  under `Imported`, so that OpenGL restores their contents too.
- **Memory objects that import the memory of Vulkan** (`cl_khr_external_memory`) are created
  again from the export that the Vulkan state restore makes; Vulkan restores their contents.
- **Objects acquired by OpenCL when the range starts** are released before the state restore,
  so that their API reads their contents, and acquired again on their queue at its end.
- **Events created from OpenGL syncs** (`clCreateEventFromGLsyncKHR`) completed before the range
  as far as OpenCL is concerned, and are completed user events in the new stream.
- **Semaphores imported from another API** get their payload from the export that API restores,
  signaled if it was signaled when the range starts.

Compare as for a stream with OpenCL only, with the launches of the frames of the range in the
`Kernels` of the `Dump` plugin for the full stream.

### Ranges of launches

`Common.Player.Subcapture.OpenCL.Launches` cuts a shared stream as a stream with OpenCL only, so
that work of OpenGL or Vulkan that never ends a frame, such as a unit that never swaps buffers,
can be cut too. The state restore of all APIs comes before the first command of the first
launch of the range, in the middle of a frame of the other API, and the new stream ends after
the last launch of the range for all APIs; a range from launch 1 starts at the first command of
the stream. Frames that the other API ends inside the range are in the new stream, but end
neither the range nor the new stream. It takes two runs, as a range of frames does, and the
analysis files are `<stream directory name>_launches-<range>_<api>_analysis.yml`.

## Where it stops

The player stops with an error, and writes no stream, rather than write one that replays
differently:

- `Launches` and `Frames` both set, or neither of them a range, on a stream with OpenCL and
  another API, and `Frames` set on a stream with OpenCL only;
- `Launches` empty or not a range on a stream with OpenCL only, and `Common.Player.Execute`
  off;
- with the frame loop on (`Common.Player.Loop`) and for a stream in the legacy format, whose
  readers do not give the size of each command;
- in a shared stream, at the start of the range, for a memory object made of an OpenGL object
  that the OpenGL recorder did not record, that the application deleted before the range, or
  whose contents the OpenGL state restore does not restore (a texture of a target it does not
  handle; the error tells the target); for imported memory whose exporting object is gone or
  whose contents the exporting API does not restore in full; for a semaphore whose import has
  no export restored; and for a semaphore that exported its payload before the range;
- at the start of a later range, while a command enqueued before it waits for a user event
  whose status was not set (the queues could not finish; the error names the command and the
  event), while a memory object the application released is still mapped, while a context
  with memory to restore or a signaled semaphore has no queue, while an object is acquired by a
  queue the application released, or for an image with mip levels;
- at a command of a later range that uses a pipe created before the range, whose contents the
  host cannot read back;
- at an enqueue of a kernel in a later range whose program has variables in the global address
  space (OpenCL C 2.0 program-scope variables) when a kernel of that program ran before the
  range: the state restore builds the program again, and the variables would start from their
  initial values;
- at the exit, for a range past the last launch of the stream; the log names the number of
  launches.



Fine-grained system SVM, memory of the host that a device shares without an allocation, is not
recorded at all.
