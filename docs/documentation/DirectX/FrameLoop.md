---
icon: material/microsoft
title: Frame loop
---

# Frame loop

Frame loop replays a range of frames `S` to `E` of a DirectX 12 stream several times. The player
plays frames `1` to `E`, then frames `S` to `E` again until the range has been played the requested
number of times, then the rest of the stream. Before every repetition, the GPU state the range
changed is put back to what it was when the range first started, so every iteration renders the
same thing.

## Options

| Option | Meaning |
|---|---|
| `Common.Player.Loop.Enabled` | Enables the frame loop. |
| `Common.Player.Loop.Frames` | Range to loop: `S` or `S-E`, frames numbered from 1. `S` must be 2 or later, since frame 1 creates the objects the range uses. In streams that start with a state restore, `S` must come after the frame that holds the state restore. |
| `Common.Player.Loop.Iterations` | Number of times the range is played (default 1, which plays the stream normally). Playback then continues with frame `E + 1`. `0` repeats the range until the window is closed or the played frame count reaches `Common.Player.ExitFrame`; the frames after `E` are then never played. |

The frame counter keeps increasing during the loop, so `Common.Player.ExitFrame` counts every
played frame: with a range of `L = E - S + 1` frames played `k` times, frame `E + n` of the stream
is played frame `E + (k - 1) * L + n`.

## Two runs: analysis, then loop

The first run with the frame loop enabled **analyzes** the stream. The player plays the stream
normally (without looping), records for every frame what the loop needs to know, and writes
`frameLoopAnalysis.txt` next to the stream. It then asks you to run again.

Later runs find the file and **loop**. The analysis covers every played frame, so any range can be
looped afterwards without analyzing again. An analysis run stopped early with
`Common.Player.ExitFrame` covers only the frames played; ranges beyond them are rejected.

```bash
# Analysis (once per stream); ExitFrame keeps it short on long streams
gitsPlayer.exe --Common.Player.Loop.Enabled --Common.Player.Loop.Frames 2-3 --Common.Player.ExitFrame 10 C:\path\to\stream.gits2

# Play frames 2-3 three times, then the rest: frame 1, then 2, 3, 2, 3, 2, 3, then 4, 5, ...
gitsPlayer.exe --Common.Player.Loop.Enabled --Common.Player.Loop.Frames 2-3 --Common.Player.Loop.Iterations 3 C:\path\to\stream.gits2

# Repeat frames 2-3 until the window is closed
gitsPlayer.exe --Common.Player.Loop.Enabled --Common.Player.Loop.Frames 2-3 --Common.Player.Loop.Iterations 0 C:\path\to\stream.gits2
```

The stream folder must be writable for the analysis run; it fails immediately otherwise. Delete
`frameLoopAnalysis.txt` to analyze again, for example after updating GITS. A file that belongs to
another stream (different name or size), has an unknown format version or is malformed is rejected
with an error asking you to delete it.

## What is restored

Before every repeated iteration, with the GPU idle:

- **Resource contents** of the *write set*: every resource that allows unordered access, render
  target or depth stencil writes, and every resource the analysis recorded as written in the range
  by copies, resolves, query resolves, stream output, DirectStorage requests or CPU writes. This
  includes render targets and depth stencils the application uses without initializing them (no
  clear, discard or copy): their contents carry over from frame to frame in practice. The debug
  layer reports the backup copy of such a resource as a use of an uninitialized resource. Contents
  are backed up when the range first starts: resources on GPU-only heaps into committed copies in
  video memory, buffers on CPU-visible heaps into system memory. The log shows the number and size
  of the backed-up resources. If the video memory budget is too small for the backups, the loop
  fails; loop the stream on a system with more video memory.
- **Resource states** of textures. Buffers and textures with simultaneous access are always in
  the common state when the GPU is idle.
- **Fence values**, including the values `DirectX.Player.NonIncrementalFenceWait` tracks.
- **Objects.** No object is destroyed while the range repeats: a release in the range that would
  destroy one is skipped in every iteration but the last, which releases objects as the stream
  does. Reference counts of the objects that exist when the range starts are put back before
  every iteration. An object the range creates is replaced when the next iteration creates it
  again; the replaced objects are released when the loop ends, and the log shows how many. With
  `Iterations: 0` they are never released, so memory use grows with every iteration of a range
  that creates objects.
- **Command lists** the range leaves open for recording are closed, so the range can reset them
  again.
- **Command lists recorded before the range.** A command list belongs to the frame that executes
  it, whenever it was recorded: some applications record command lists at the end of a frame and
  execute them in the next one. The player keeps the commands recorded into command lists from the
  earliest frame in which the range's command lists were recorded (and at least from the frame
  before the range), and records again, before every repeated iteration, the command lists recorded
  before the range that the range executes or finishes recording, and the bundles recorded before
  the range that the range executes and then records again. The log shows how many.
- **Swap chain back buffer indices.** There is no API to move a back buffer index backwards, so the
  player presents extra frames until the index is back to its value at the start of the range,
  copying the frame presented last into each of them. When the range length is not a multiple of
  the swap chain buffer count, the window shows the last frame again between iterations.

## What is not restored

- **Acceleration structure contents.** Full builds in the range rebuild them every iteration. In
  place updates start from the previous iteration's result; the player logs a warning when the
  range has them, and iterations may differ.
- **Driver-internal history** of temporal middleware such as XeSS or XeFG. Iterations of frames
  that use it may differ.
- Values written with `WriteBufferImmediate`, which the range writes again in every iteration.
- **Descriptors.** A descriptor that exists when the range starts and that the range overwrites
  keeps the overwritten value in the next iteration.
- **XeLL and XeFG frame ids.** They must keep increasing, so the ids of every repeated iteration,
  and of the frames after the loop, are shifted by the span of ids of the first iteration. XeLL
  markers of frames whose simulation started before the range are dropped in repeated iterations
  and after them, since they would be incomplete. Latency
  reports of looped frames are therefore not those of the original frames.

## Not supported

The player fails with an error naming the frame and the case when the range:

- creates a swap chain or resizes its buffers,
- uses enhanced barriers, or the resource states at the start of the range were set with them,
- changes tile mappings,
- destroys an object that exists when it starts in a way the player cannot prevent (the player
  holds fewer references than the application did),
- writes a texture on a CPU-visible heap.

The cases found in every frame are listed in `frameLoopAnalysis.txt` (`unsupported` lines), which
helps to choose a range that can be looped. The error also names the closest start frames with the
same end frame that can be looped.
