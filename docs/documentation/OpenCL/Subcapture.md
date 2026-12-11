---
icon: octicons/cpu-24
title: Subcapture
---

# Subcapture (OpenCL)

Subcapture trims a stream with OpenCL commands only down to a range of kernel launches. It
produces a new stream that holds the state the range starts with, the commands of the range,
and what completes their work, so that it replays the launches of the range as the full stream
does. The trimming happens while `gitsPlayer.exe` replays the full stream, driven by the shared
`Common.Player.Subcapture` options, as for [Vulkan](../Vulkan/Subcapture.md).

## Options

- `Common.Player.Subcapture.Enabled` switches subcapture on.
- `Common.Player.Subcapture.OpenCL.Launches` is the range: a launch (`5`) or an inclusive range
  (`3-6`). Launch *N* is the *N*-th `clEnqueueNDRangeKernel` of the stream, across all queues
  and threads, as the `Dump` plugin numbers them; `clEnqueueTask` is not a launch, and a range
  holds it with the other commands. A stream with OpenCL only has no frames, so
  `Common.Player.Subcapture.Frames` stays empty.
- `Common.Player.SubcapturePath` is the directory of the new stream; `%r%` in it is
  `launches-<range>`.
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

## Where it stops

The player stops with an error, and writes no stream, rather than write one that replays
differently:

- `Launches` set, or subcapture enabled at all, on a stream with OpenCL and another API;
- `Frames` set on a stream with OpenCL only, `Launches` empty or not a range, and
  `Common.Player.Execute` off;
- at the start of a later range, while a command enqueued before it waits for a user event
  whose status was not set (the queues could not finish; the error names the command and the
  event), while a memory object the application released is still mapped, while a context
  with memory to restore or a signaled semaphore has no queue, or for an image with mip
  levels;
- at a command of a later range that uses a pipe created before the range, whose contents the
  host cannot read back;
- at the exit, for a range past the last launch of the stream; the log names the number of
  launches.

Subcapture of streams shared with OpenGL or Vulkan is not supported yet.



Fine-grained system SVM, memory of the host that a device shares without an allocation, is not
recorded at all.
