---
icon: simple/opengl
title: Resource Dumping
---

## Dump OpenGL draw images

```text
gitsPlayer <stream> --OpenGL.Player.RenderTargetsDump.Enabled --OpenGL.Player.RenderTargetsDump.Frames=12-13 --OpenGL.Player.RenderTargetsDump.Draws=17-20
```

This selects draws 17 through 20 in **each** of replay frames 12 and 13. When draw dumping is
enabled, both ranges are required; if either is missing, the player logs an error and stops. Both
ranges use 1-based replay numbering. Draw ordinals reset at each stream frame boundary. Use
comma-separated entries for multiple selections and `start-end:stride` for a stepped range. For
example, `Draws=1,17-23:3` selects draws 1, 17, 20, and 23 in each selected frame. Explicit array,
element, mesh and transform feedback draws count, including one ordinal per supported multi-draw
call. Skipped calls, immediate-mode draws, clears, blits, dispatches, display list compilation and
execution, and subcapture restore commands *are not numbered* and thus can't be selected.

The player writes `frame00000012_draw00000017.png`-style files to `--outputDir`, or to
`gitsScreenshots/gitsPlayer` under the stream directory by default. Each PNG shows the whole first
active color output after the draw, not just the pixels that the draw changed. For window buffers,
this is not necessarily the buffer presented at swap. Only unsigned-normalized color components of
at most 8 bits are supported. Multisampled framebuffers and layered or cube-map texture attachments
are not supported. Compatibility profile pixel transfer state may affect the image.

To find a draw before dumping it, replay with `--Common.Shared.Trace.Enabled`. Player's post-call
trace log marks each *numbered* draw call as `Frame #M Frame Draw #N` and prints the command key at
the start of the line. Both pre-call and post-call traces mark stream frame boundaries as `Frame #M
end`.

The player logs an error for each matched draw it cannot dump and continues replay. The log includes
the frame, draw ordinal, and command key. If any matched draw failed or no draws matched at all, the
player logs a summary error at the end of replay. Images already written are kept. These dump errors
do not change the player's exit status.

Readback is synchronous and is not intended for performance measurement.
