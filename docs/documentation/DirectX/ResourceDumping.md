---
icon: material/microsoft
title: ResourceDumping
---

## RenderTargetsDump

Dumps render targets and depth stencil on draw commands.

### Usage
1. Use trace file to find the desired draw call numbers, which are marked: `Frame #M Frame Draw #N`.
2. Configure the RenderTargetsDump option using the draw and frame numbers.
3. Replay the stream. Resources are dumped to stream_dir/render_targets or to `OutputDir`.

### File names
1. Execution identifying part: `draw_e_Frame#.Execute#.CommandList#.CommandListDraw#`.
2. Trace file identifying part: `_f_Frame#_d_Draw#`.
3. Render target or depth stencil: `_rt_Slot#` or `_ds`.
4. Object key.
5. Format.
6. Optional: plane#, array#, mip#, slice#.

## DispatchOutputsDump

Dumps UAV bound textures on dispatch commands.

Requires an analysis run which analyzes the state of descriptor heaps on execute command lists to determine which resources can be accessed by dispatch calls.

### Usage
1. Use trace file to find the desired dispatch call numbers, which are marked: `Frame #M Frame Dispatch #N`.
2. Configure the DispatchOutputsDump option using the dispatch and frame numbers.
3. Replay the stream. Analysis file is generated in current working directory.
4. Replay the stream. Resources are dumped to stream_dir/dispatch_outputs or to `OutputDir`.

### File names
1. Execution identifying part: `dispatch_e_Frame#.Execute#.CommandList#.CommandListDispatch#`.
2. Trace file identifying part: `_f_Frame#_d_Dispatch#`.
3. Slot#.
4. Object key.
5. Format.
6. Optional: plane#, array#, mip#, slice#.

## Image conversion

Textures dumped to PNG or JPEG are converted to 8 bit RGB so that their content is visible. The
conversion depends on the format of the texture. Alpha is not written. DDS dumps keep the raw
values.

| Format | Image |
|---|---|
| UNORM and sRGB with two or more channels | The values as they are. |
| UNORM with a single channel | Grayscale, with 0 black and 1 white. |
| SNORM | -1 is black and 1 is white. A single channel is written in grayscale. |
| Float | Stretched from the range of the values in the image. |
| Integer | Each channel is stretched from the range of its values in the image. |
| Depth | Grayscale, stretched from the range of the values in the image. |
| Stencil | The colors of a fixed palette. |
| Video, packed (`AYUV`, `Y410`, `Y416`, `YUY2`, `Y210`, `Y216`) | Converted to RGB as BT.601 limited range video. |
| Video, planar (`NV12`, `P010`, `P016`) | An image for each plane: `plane_0` is luma in grayscale, `plane_1` is chroma in its own size, with U in red and V in green. |
| Video, palettized (`AI44`, `IA44`, `P8`, `A8P8`) | The palette is not a part of the texture, so the palette indices are written in the colors of a fixed palette. |

Textures in `420_OPAQUE` format are not dumped, as their data can't be copied.

UNORM, SNORM, stencil and video values are always mapped the same way, so their images can be
compared directly. Value 0 of stencil and of a palette index is black.

Depth, float and integer values are stretched: the lowest value in the image is black and the
highest is white. The range differs between images, so the brightness of two such images cannot
be compared directly, and an image holding a single value is black. A single channel is written
in grayscale, two channels are stretched separately, and three or more float channels are
stretched from their common range to keep the hue. In the latter case the brightest 0.5% of the
pixels are left out of the range and written as the highest value, as a few very bright pixels
would make the rest of the image dark.

For `ResourcesDump`, `TextureRescaleRange` selects the part of the range that is stretched,
without leaving the brightest pixels out. With this option the UNORM and SNORM values are
stretched as well, except for `R8G8B8A8` and block compressed color formats.

Render targets of typeless textures are interpreted in the format of their view. Other typeless
textures are interpreted as UNORM, or as float for 32 bit channels and BC6H. Formats with stencil
are dumped to separate images, `plane_0` being depth and `plane_1` stencil.
