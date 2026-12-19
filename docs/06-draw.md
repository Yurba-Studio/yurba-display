# Drawing

`yurba/display/draw.h`, namespace `yurba::display::draw`, target `yurba-display-draw`. 2D drawing: shapes, paints,
bitmaps, image effects, text from DirectWrite, and window frames. It draws with
[Direct2D](https://learn.microsoft.com/en-us/windows/win32/direct2d/direct2d-portal) on one Direct3D 11 device per
process, with video support and multithread protection; video decoders, swap chains and Direct2D share it, so textures
pass between them without copies. Calls may come from any thread.

```cpp
namespace draw = yurba::display::draw;

auto surface = draw::device::get().create_window_surface(hwnd);
if(surface->prepare(width, height))
{
    draw::context* c = surface->begin_draw();
    c->clear(draw::color::rgb(0xffffff));
    c->fill_rounded_rect({20, 20, 220, 120}, 8, 8, draw::paint::of(draw::color::rgb(0x3060c0)));
    if(surface->end_draw()) surface->present();
}
```

## Types

| Type | Description |
| --- | --- |
| `point`, `size`, `rect` | Floats in the context's space; `rect::infinite()`. |
| `matrix` | A 2D affine transform with row vectors (`x' = x * m11 + y * m21 + dx`): `scale`, `translation`, `rotation` (clockwise degrees about a point), `*` (this, then the other), `apply`, `bounds`, `invert`. |
| `color` | Straight alpha, 0..1; `color::rgb(0xRRGGBB, alpha)`. |
| `paint` | `solid`, `linear` or `radial` gradient (stops, `spread`), or `pattern` (a bitmap repeated from its origin, extend per axis, filter); with `opacity` and its own `transform`. |
| `stroke` | Caps at both ends and on dashes, `line_join`, `miter_limit`, dashes in stroke widths, `dash_offset`, `hairline` (one device pixel whatever the transform). |
| `layer` | What `push_layer` draws through: content bounds, a mask path with its transform, an opacity or an opacity paint. |

## `path`

A shape, shared by its copies; a write goes to a copy while others share it. The backend makes its own form of a
path once and keeps it with the path.

| Member | What it does |
| --- | --- |
| `from_rect`, `from_ellipse`, `from_rounded_rect` | |
| `from_group(parts, rule)` | The parts filled together; with `even_odd` an inner part cuts a hole. |
| `transformed(m)`, `combined(other, mode)` | `unite`, `intersect`, `xor_`, `exclude`. |
| `move_to`, `line_to`, `cubic_to`, `arc_to`, `close` | `arc_to` is SVG's elliptical arc; a figure left open is filled as closed but stroked open. |
| `set_fill_rule`, `add_figure` | |
| `bounds(m, stroke_width, style)` | In the space `m` takes the shape to; with a width, the stroked outline's bounds. |
| `fill_contains`, `stroke_contains` | Hit tests. |

`glyph_outline(run, origin)` turns a run of glyphs into a path.

## `context`

Draws into a bitmap; one thread uses a context at a time.

| Member | What it does |
| --- | --- |
| `begin_draw()`, `end_draw()` | `end_draw` is false when the device was lost: what was drawn since `begin_draw` is gone. |
| `set_target(image*)` | Nothing is drawn while the target is null. |
| `flush()` | Submits what is drawn so far, for a reader outside this interface such as a shared texture. Effects, copies and other contexts of the thread see everything drawn without it. |
| `generation()` | Tags what the context makes; 0 while its device is lost. |
| `set_transform`, `transform`, `set_primitive_blend`, `set_text_antialias` | |
| `clear`, `fill_rect`, `stroke_rect`, `fill_rounded_rect`, `stroke_rounded_rect`, `fill_ellipse`, `stroke_ellipse`, `draw_line`, `fill_path`, `stroke_path` | |
| `draw_gradient_mesh(patches)` | Coons patches with a colour at each corner. |
| `draw_box_shadow(shadow)` | A CSS box shadow: a `rounded_box` (rectangle and four corner radii) blurred by `sigma`, outside another `rounded_box` (inside it when `inset`). |
| `draw_glyphs(origin, run, paint, solid)` | Shaped glyphs of one DirectWrite face; `solid` colours the glyphs that take no other paint and its alpha scales colour layers. |
| `draw_text_layout(origin, layout, paint)` | An `IDWriteTextLayout`. |
| `draw_bitmap`, `draw_image` | A bitmap into a rectangle; an image at an offset with a composite mode. |
| `push_clip`, `pop_clip`, `push_layer`, `pop_layer` | |
| `create_bitmap(width, height, options, pixels, pitch)` | `bitmap_options`: `target`, `cpu_read`, `cannot_draw`, `overwritten` (a Direct3D 11 texture every pixel of which is drawn each time), alpha mode. |
| `create_bitmap(ID3D11Texture2D*, options)` | A bitmap over a BGRA texture of the device, such as a swap chain buffer. |
| `create_drawn_bitmap(width, height, draw)` | A bitmap of what `draw` does on a context given to it, transparent before that. Works between `begin_draw` and `end_draw`. |
| `create_effect(kind)` | Gaussian blur, shadow, colour matrix, opacity, crop, affine transform, blend (26 modes), composite, alpha mask, blur along one axis (`set_blur`, `set_vertical`), a table for each channel (`set_tables`), dilate and erode (`set_morphology`, radii up to 49), `k1·a·b + k2·a + k3·b + k4` (`set_arithmetic`); inputs are bitmaps or other effects. |
| `record(draw)` | What `draw` does, kept as an image; called outside `begin_draw`. |

`bitmap` has its size and alpha mode, `copy_from`, `write` (BGRA rows) and `map`/`unmap` for a `cpu_read` bitmap.

## `device`

`device::get()` is the process's drawing device. A lost device is made again and `generation()` changes; what an older
generation made must not be used.

| Member | What it does |
| --- | --- |
| `static software_device()` | The device that draws in memory, whichever `get()` gives. |
| `static prefer_adapter(luid)` | Before the first `get()`: a given GPU (a game's, so shared textures stay on one GPU) instead of the one that drives the primary monitor. |
| `static use_device(gpu::device*)`, `static hosted()` | Draws on a program's own Direct3D 12 or Vulkan device through a [shared](07-gpu.md) one, from the next generation on; null goes back. Call it on that device's thread while no other thread draws. `false`: the device can't be shared (Direct3D 11) and drawing stays on its own. `hosted` tells which is in use. |
| `create_shared_picture(width, height)` | While `hosted`: a copy of a bitmap the program samples. `update(bitmap, parts)` copies the changed parts, `texture()` goes to the program's `gpu::device::view_of`. Null otherwise. |
| `adapter_luid()` | The GPU in use, `(HighPart << 32) \| LowPart`. |
| `gpu_memory(local, non_local)` | The process's GPU memory; on an integrated GPU the local part is system memory. |
| `generation()`, `lost(generation)` | `lost` after `end_draw` was false or a swap chain was lost. |
| `max_bitmap_size()`, `software()` | `software`: no GPU, drawing on WARP. |
| `trim(unused_ms)` | Frees caches unused for that long; any thread. |
| `drop_unused(unused_ms)` | Lets go of the shadows kept and unused for that long; cheap, for a timer; any thread. |
| `thread_context()`, `new_context()` | The calling thread's context, made on first use; a new one. |
| `paint_pixels(pixels, width, height, draw)` | Draws into premultiplied BGRA pixels without the GPU. |
| `create_window_surface(hwnd)` | A window's frame through a flip-model swap chain. |
| `create_dc_target()` | Draws in software into a GDI device context, opaque at 96 DPI, so ClearType text matches GDI's. |

`YURBA_DRAW` picks the backend `get()` gives:

| Value | Backend |
| --- | --- |
| `d2d` (the default) | Direct2D on the shared Direct3D 11 device. |
| `gpu` or `dx11` | Drawing with [`display::gpu`](07-gpu.md) on the same Direct3D 11 device, without a Direct2D device context. `paint_pixels` and `create_dc_target` draw in software. |
| `dx12`, `vulkan` | The same on a Direct3D 12 or Vulkan device of the same GPU; Direct3D 11 where that can't start. |
| `cpu` | Everything in software into premultiplied BGRA memory; window surfaces present through GDI. |

`device_lock` keeps other threads' drawing out while this thread uses the device's Direct3D 11 immediate context.
`dwrite_factory()` is the process's DirectWrite factory, for fonts and text layouts.

## `window_surface`

| Member | What it does |
| --- | --- |
| `prepare(width, height)` | Device pixels; `complete()` is false after the frame was made again, so everything must be drawn. |
| `begin_draw()`, `end_draw()` | A context on the frame; `end_draw` is false when the device was lost and the next `prepare` makes everything again. |
| `frame()`, `width()`, `height()` | |
| `scroll(dx, dy)` | Moves the frame's pixels; false means everything must be drawn. |
| `present()` | |
| `set_margin(px)`, `set_margin_color(c)` | Extra buffer pixels for a growing window, set before the first `present`, and the colour shown there. |
| `set_overlay(fn)` | Drawn over the frame on every `present`; `frame` is what backdrop filters read. |
| `release()` | |

## Video

`yurba/display/video.h`: `frame_device(&generation)` is the Direct3D 11 device drawing runs on, read together with its
generation; video frames and textures shared with drawing are made on it. A `video_source` (a player, a camera, frames from another process) gives its newest frame as
a BGRA texture of the shared device with the generation it was made in. `draw::video_bitmap(context, source)` is that
frame as a bitmap of the context, kept with the texture until it changes; `draw::draw_video(context, source, rect)`
draws it and tells the source the size it was drawn at, so it can decode smaller. `frame_slot` holds a source's frame
and uploads BGRA pixels into it.

Next: [GPU](07-gpu.md).
