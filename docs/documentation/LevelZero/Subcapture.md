---
icon: octicons/cpu-24
title: Subcapture
---

# Subcapture (Level Zero)

Subcapture trims a stream with Level Zero commands only down to a range of kernel launches. It
produces a new stream that holds the state the range starts with, the commands of the range and
the waits for their work, so that it replays the launches of the range as the full stream does.
The trimming happens while `gitsPlayer.exe` replays the full stream, in one run.

Where the player cannot write a stream that replays as the original one, it stops with an error
instead; see [What cannot be subcaptured yet](#what-cannot-be-subcaptured-yet).

## Options

- `Common.Player.Subcapture.Enabled` switches subcapture on.
- `Common.Player.Subcapture.Launches` is a range of launches: a launch (`5`) or an
  inclusive range (`3-6`). Launch *N* is the *N*-th appended kernel launch of the stream, across
  all command lists and threads, as the `Dump` and `Benchmark` plugins number them.
  `Common.Player.Subcapture.Frames` stays empty.
- `Common.Player.SubcapturePath` is the directory of the new stream; `%r%` in it is
  `launches-<range>`.
- `Common.Player.Subcapture.CompressionType` is the compression of the new stream.

``` bat
gitsPlayer.exe --Common.Player.Subcapture.Enabled --Common.Player.Subcapture.Launches 3-6 <stream directory>
```

`Common.Player.Execute` must stay on, since the state is read back from the replay.

## What the new stream holds

A range from launch 1 needs no state restore: the new stream holds the commands of the stream
from its start to the end of the range.

A later range starts with a state restore. The player waits for the work of every immediate
command list and command queue, and writes:

1. The commands that created the objects the application holds and those that gave them their
   state, such as kernel arguments and group sizes.
2. The advice given for the memory with `zeCommandListAppendMemAdvise`, by an immediate command
   list or by a regular one that was executed.
3. The contents of every allocation of device, host and shared memory, and of the memory the
   application passed to commands without allocating it through Level Zero. Device memory is
   filled through temporary host memory of the restore.
4. The commands the regular command lists hold, appended again in the order of the stream,
   each launch with the state its kernel had when it was appended.
5. The signals of the events and fences that are signaled.

The commands of the range follow, then a wait for every immediate command list and command
queue. A range ends before the command that follows its last launch, so what the application
reads back after that launch is not part of the new stream.

### Regular command lists

A launch on a regular command list is numbered when it is appended, but runs when the list is
executed. A range that holds such a launch therefore lasts until each of those lists was
executed, reset or destroyed, and the new stream holds all commands up to there, also launches
after the range. A range with a launch of a list that none of these happens to lasts until the
end of the stream. The range selects appends, so a single execution of a list that runs several
times cannot be chosen by its number.

The state restore appends the launches of the lists again, so they count as launches of the new
stream: its launch numbers differ from those of the original stream. The keys of the commands
stay the same, so entries of the `Dump` plugin can be compared by `Key`.

## What cannot be subcaptured yet

The player stops with an error, and writes no stream, if:

- the range starts after launch 1 and, at that point, the application holds an image, memory
  imported from a handle, a module with global variables that kernels can write (constant ones
  are supported), a build log of a module it destroyed or failed to build, memory of which it
  exported a Windows handle, or commands on a regular command list that gave the id of a
  mutable command and was not reset;
- the range executes a regular command list that was filled before it with commands that use a
  kernel, event, source context of a copy or other object destroyed since, or memory freed
  since and not allocated again at the same address with room for all the bytes the command
  uses;
- the range starts after launch 1 and follows advice for memory the application did not
  allocate through Level Zero;
- the range starts after launch 1 and follows `zeContextMakeMemoryResident` for memory the
  application did not allocate through Level Zero, or an eviction of only a part of memory made
  resident;
- the range starts after launch 1 and follows a command whose state the restore does not
  reproduce, such as one of virtual memory, of counter-based events created by their own
  function, of IPC handles, of external semaphores, of metric queries, of the inspection of
  module linkage, of the information logs of Sysman, of a cache reservation or cache advice, or
  of a setting changed through Sysman, such as a power or frequency limit. The error names the
  command;
- the work of the replay, or a blocking call of it, does not complete where the range starts or
  ends, as it waits for a signal of a later command, such as one the host gives;
- the range appends a launch or command lists to a command list that captures into a graph;
- the stream has fewer launches than the range.

A stream that Level Zero shares with another API cannot be subcaptured.
