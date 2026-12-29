# Architecture

## The pieces

```mermaid
flowchart LR
    W["window"] --> H["HWND (no redirection bitmap)"] --> T["DirectComposition target"] --> V["visual"] --> S["surface (flip swap chain)"]
    D["device<br/>ID3D11Device + immediate context<br/>+ IDXGIFactory2 + IDCompositionDevice"] --> S
```

A program with several windows makes one device and one surface per window.

## Source layout

```
include/yurba/display/   gpu.h, window.h, monitor.h, d3d11.h, d3d12.h, vulkan.h
src/common/              adapter: picking the GPU; swap_chain: the DXGI swap chain both Direct3D surfaces make
src/window/              window, message_window, monitor
src/d3d11/               device, surface
src/image/               image: reading and writing pictures through WIC
src/d3d12/               device, surface
src/vulkan/              loader (vulkan-1.dll and the function table), device, surface; internal.h is what they share
src/draw/                types and path: the API's own types; raster: paths flattened into lines; coverage: the lines
                         filled into strips; glyphs: glyph masks, colour layers and text layout runs from
                         DirectWrite; mesh.h: Coons patch cells; bounds.h: the context that finds where a recording
                         reaches; box_shadow: the outlines of a shadow and the way to draw it with an effect
src/draw/d2d/            the backend on Direct2D: shared (the process's device and factories), draw (the draw types),
                         shadow_cache, video (frames as textures), window_surface
src/draw/gpu/            the backend that batches shapes for display::gpu: backend (a device and its shaders), texture
                         (textures, those of Direct3D 11 among them), bitmap, context and shapes (the batch), plan
                         (what of it is drawn and how), text, layers, effects, device, window_surface, atlas (glyphs);
                         quad.hlsl, plain.hlsl and filter.hlsl (built by fxc into bytecode headers), spirv/ (the same
                         for Vulkan, made by tools/spirv)
src/draw/cpu/            the software backend: pixmap (pixels), shader (paints), blend, context, shadow, text, resample
                         (cubic images), effects (the graph), filters and blur (what each effect does), simd (pixels
                         as SSE2 vectors), record, device
src/gpu/                 common: what all backends share; d3d11/, d3d12/, vulkan/: device and commands of each
                         (vulkan/reflect: reading SPIR-V bindings)
```

`common` and `window` build `yurba-display`; each API folder is a target of its own on top of it.

## Sharing a device

A renderer that draws with Direct2D on worker threads uses the device's one immediate context from those threads.
Copying its output into the swap chain on another device costs a cross-device copy per frame and, on a laptop with
two GPUs, can load the second GPU's driver into the process (tens of megabytes). `device::adopt` wraps the renderer's
own device instead, with `enter` and `leave` that take the renderer's lock (for Direct2D: [`ID2D1Multithread::Enter`](https://learn.microsoft.com/en-us/windows/win32/api/d2d1_1/nf-d2d1_1-id2d1multithread-enter)
and `Leave`). Every use of the immediate context inside the library is between the two; a program that uses the
context itself takes `device::lock`.

## Choosing the GPU

On a hybrid laptop DXGI's default adapter is often the discrete GPU, and DXGI even lists the panel's output under it,
while the integrated one drives the panel. Rendering on one and presenting on the other copies every frame between
them and loads both drivers into the process. So the default (`gpu::display`) asks the display driver which adapter
scans out the primary monitor ([`D3DKMTOpenAdapterFromGdiDisplayName`](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3dkmthk/nf-d3dkmthk-d3dkmtopenadapterfromgdidisplayname)) and makes the device there; on a laptop's own
screen that is the integrated GPU and the discrete one stays asleep. `adapter_luid` overrides it, for example to stay
on a game's GPU so shared textures don't cross adapters.

## Composition or not

A composition surface (`surface_options::composition`, the default) is a swap chain made with
[`CreateSwapChainForComposition`](https://learn.microsoft.com/en-us/windows/win32/api/dxgi1_2/nf-dxgi1_2-idxgifactory2-createswapchainforcomposition) and set as the content of a DirectComposition visual on the window. Together with
[`WS_EX_NOREDIRECTIONBITMAP`](https://learn.microsoft.com/en-us/windows/win32/winmsg/extended-window-styles) this lets the swap chain have premultiplied alpha, so Mica, acrylic and the desktop show
through transparent pixels, and DWM keeps no second copy of the window. A window surface
([`CreateSwapChainForHwnd`](https://learn.microsoft.com/en-us/windows/win32/api/dxgi1_2/nf-dxgi1_2-idxgifactory2-createswapchainforhwnd)) is the classic path, for windows that need a redirection bitmap.

The swap chain is [`FLIP_SEQUENTIAL`](https://learn.microsoft.com/en-us/windows/win32/api/dxgi/ne-dxgi-dxgi_swap_effect) with two buffers and a maximum frame latency of 1: [`Present(1)`](https://learn.microsoft.com/en-us/windows/win32/api/dxgi/nf-dxgi-idxgiswapchain-present) blocks until a
buffer is free, which paces a render loop to the display without a timer.

A third kind shows the swap chain in a DirectComposition surface handle (`composition_surface`): one process owns the
window and binds the handle to a visual, another draws and presents into it. A renderer that draws in a separate
process uses it so the window never leaves the process that owns it.

A swap chain that is resized often (a window being dragged larger) can use `no_scaling`: its buffers are larger than
the window by a margin and are not stretched, so [`ResizeBuffers`](https://learn.microsoft.com/en-us/windows/win32/api/dxgi/nf-dxgi-idxgiswapchain-resizebuffers) runs only when the window outgrows them. With
`waitable_latency`, a render thread waits on `frame_wait()` before drawing instead of blocking in [`Present`](https://learn.microsoft.com/en-us/windows/win32/api/dxgi/nf-dxgi-idxgiswapchain-present).

## DPI and sizes

The process should be per-monitor aware (v2). Window sizes in options are DIPs, converted with the DPI of the monitor
the window opens on, and [`AdjustWindowRectExForDpi`](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-adjustwindowrectexfordpi) adds the frame. [`WM_DPICHANGED`](https://learn.microsoft.com/en-us/windows/win32/hidpi/wm-dpichanged) moves the window to the rectangle
Windows suggests; `on_resize` gets the new scale even when the size in pixels doesn't change, because what is drawn
must change.

## Frameless windows

A frameless window keeps [`WS_THICKFRAME`](https://learn.microsoft.com/en-us/windows/win32/winmsg/window-styles) and the caption bit, so snapping, Aero Shake and the minimize and maximize
animations still work, and removes the frame in [`WM_NCCALCSIZE`](https://learn.microsoft.com/en-us/windows/win32/winmsg/wm-nccalcsize). A maximized window's frame would hang off the
monitor, so its client area is inset by the frame's width. [`WS_SYSMENU`](https://learn.microsoft.com/en-us/windows/win32/winmsg/window-styles) is left out, or DWM draws ghost caption
buttons through a transparent or Mica title bar. A one-pixel frame extended into the client area keeps the window's
shadow. The caption is the program's (`on_hit_test`).

The library answers the resize edges. On the left, the right and the bottom they are a transparent strip outside the
client area, as wide as the frame of other Windows windows, so a scroll bar at the window's edge gets the mouse up to
its last pixel. The window rectangle is larger than what is seen by these strips. The top edge is inside the client
area. Maximized, full-screen and `resizable = false` windows have no edges. With such edges Windows adds a title bar
to what screen readers see, so the window answers
[`WM_GETOBJECT`](https://learn.microsoft.com/en-us/windows/win32/winauto/wm-getobject) for `OBJID_TITLEBAR` with an
error.

## Child windows

A child window gets every message in `on_message` before the library looks at it, because a child usually has its
own window procedure already (scroll bars in its non-client area, its own painting) and the library adds little to a
child: the class, the creation, `on_resize`, the cursor modes. A child often owns the object that owns its `window`
and deletes it on `WM_DESTROY`; each message call keeps a flag on its stack that the deletion sets, so the library
touches nothing of the deleted window after the callback returns.

## The mouse in games

`cursor_mode::locked` holds the cursor still with a one-pixel [`ClipCursor`](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-clipcursor) rectangle in the middle of the client area,
hides it in [`WM_SETCURSOR`](https://learn.microsoft.com/en-us/windows/win32/menurc/wm-setcursor), and reads movement from raw input ([`RegisterRawInputDevices`](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-registerrawinputdevices)): the deltas
come from the mouse itself, before Windows' pointer acceleration, and never stop at a screen edge. A mouse that
reports positions instead of movement (remote desktop, a virtual machine) is turned into deltas. The clip is a
setting of the whole desktop, so it is taken off whenever the window stops being active or the user drags its frame,
and put back on [`WM_ACTIVATE`](https://learn.microsoft.com/en-us/windows/win32/inputdev/wm-activate).

## HDR

A swap chain shows HDR when its format and colour space say so and the monitor has HDR on: `scrgb` (16-bit float,
linear, 1.0 = SDR white) is what DWM composes in anyway, and `hdr10` (10 bits, PQ) is the signal HDR10 monitors take.
On a monitor without HDR, Windows maps both to SDR, so a program can draw HDR without asking first and use
`monitor_info::hdr_on`, `sdr_white` and `max_luminance` to pick its tone mapping. `on_monitor` tells when to look
again.

## Full screen

Full screen is a borderless window over the monitor ([`WS_POPUP`](https://learn.microsoft.com/en-us/windows/win32/winmsg/window-styles), the monitor's rectangle), not DXGI's exclusive mode:
Alt+Tab, overlays and other monitors keep working, and with a flip swap chain covering the monitor DWM can hand it to
the display directly. The window's style and placement are saved and restored.

## Drawing on Direct2D

The Direct2D backend makes its device on first use, on the adapter that drives the primary monitor: on a laptop's own screen
that is the integrated GPU, and the discrete one's driver stays out of the process. `draw::device::prefer_adapter(luid)` or
`YURBA_DISPLAY_GPU` picks another. Without a usable GPU, or with `YURBA_DISPLAY_D2D=warp`, drawing uses WARP. The
device has video support, so Media Foundation's decoders can use it, and is protected for use from several threads.
Its frame latency is left as DXGI sets it; each swap chain sets its own.

A lost device (`D2DERR_RECREATE_TARGET`, a driver reset) is made again and `generation()` changes. Every GPU resource
is tagged with the generation it was made in, and resources of an older one are never used.

A video frame is a texture of its source; whoever draws it makes a Direct2D bitmap from it once and hands it back
(`keep_view`), so a frame costs no new bitmap while the texture stays the same.

Direct2D holds back what is drawn until a flush, and an effect or a copy that reads a bitmap earlier misses its last
drawing. Every bitmap therefore knows the batch (what a context drew between two flushes) that last drew into it and the
one that last read it. The context flushes only when an effect's input, a copy's source or another context's bitmap is
still held back, or when a bitmap would be overwritten while earlier draws of it are.

A box shadow is the shadow effect of its shape, drawn once into a bitmap that every context of the device draws from
(`shadow_cache`). It is kept by the shadow, the scale and the position within a pixel (in eighths) while something draws
it: 3 seconds without use, 8M pixels in all and 2M in one. Larger shadows, turned and mirrored ones and those on a
software target are drawn by the effect each time.

`window_surface` keeps the picture in a frame bitmap of its own, so the program redraws only what changed in it;
`present()` copies the whole frame into the swap chain's buffer, since flip-model buffers keep nothing. The swap chain
is larger than the window by a margin and not stretched, so it is resized only when the window outgrows the margin and
growing shows the margin colour instead of black; where the driver can't do that the buffers are stretched and sized to
the window. The buffers stop at the size of the window's monitor (`fit_swap_size`).

| Variable | Effect |
| --- | --- |
| `YURBA_DISPLAY_GPU=display` | The adapter that drives the primary monitor (the default) |
| `YURBA_DISPLAY_GPU=low` | The power-saving adapter (with the monitor on another GPU both drivers load and every frame is copied across) |
| `YURBA_DISPLAY_GPU=high` | The system's default adapter |
| `YURBA_DISPLAY_D2D=warp` | Software rendering through WARP |
| `YURBA_DRAW=gpu`, `dx12`, `vulkan` | Drawing through `display::gpu` on Direct3D 11, Direct3D 12 or Vulkan (below) |
| `YURBA_DRAW=cpu` | Drawing in software (below) |
| `YURBA_DRAW_LOG=1` | At exit, how many calls the gpu device couldn't draw, by call and reason, and how many pixels it drew and skipped; messages of the Direct3D 12 debug layer and Vulkan's validation layer as they come |
| `YURBA_DRAW_SHADOW_CACHE=0` | Direct2D draws each box shadow anew |
| `YURBA_DISPLAY_D2D_DEBUG` | Direct2D debug layer messages (debug builds) |
| `YURBA_DISPLAY_D2D_LOG=<file>` | Swap-chain failures |
| `YURBA_DISPLAY_SWAP_MARGIN=<px>` | Extra swap-chain size while a window grows (default 160, at most 1000) |

## Drawing on the GPU

The gpu device draws without a Direct2D device context. Calls become quads, batched per context, and the batch is
drawn under `device_lock` through a `display::gpu` device: one adopted on the shared Direct3D 11 device, with a device
context state of its own so other users' bindings stay as they were, or a Direct3D 12 or Vulkan device on the same GPU.
An API that can't start there or can't open Direct3D 11 textures gives way to Direct3D 11. The batch is drawn before
a bitmap is copied, written or mapped, so those see everything drawn so far. As in Direct2D, a clip applies only to
the target it was pushed on. The Direct2D factory still outlines strokes (`Widen`) and glyphs. `YURBA_DRAW_LOG=1`
counts the calls that draw nothing: a run without a font face, more than 1024 gradient stops, an image of another
backend.

Before a batch is drawn, `plan` goes over it. From back to front it drops the quads that lie wholly under an opaque one
drawn later. Rectangles on whole pixels in one colour or with a bitmap go to `plain.hlsl`, a shader without coverage,
and opaque ones are drawn without blending. A large rounded or fractional rectangle is split into a plain inside and four
bands for its edges, a large outline or shadow into the bands alone. Page backgrounds, tiles and frames are plain, so
most pixels take this path; on Wikipedia and GitHub dropping hidden quads saves about 60% of the pixels, and what an
opaque quad still covers partly is under 10% of the rest, so there is no depth buffer.

Textures are Direct3D 11's where something else makes them: video frames, swap chain buffers, the textures of a host.
On Direct3D 12 and Vulkan such a texture is opened by its NT handle, or copied through a shared texture when it has none
or has a keyed mutex. A shared fence orders the two APIs: a batch waits for what Direct3D 11 wrote before it, and
Direct3D 11's next use waits for the batch. `bitmap_options::overwritten` leaves out the copy in.

Glyphs, the strip texture, spare layer and effect textures (those used in the last two seconds, at most eight) belong to
the device and serve every context.

Paths, dashed, joined and capped strokes (outlined by Direct2D's `Widen`) and hairlines go through the rasterizer in
`src/draw/raster` and `src/draw/coverage`: curves are flattened to 0.1 device pixel (Wang's formula for cubics, SVG's arc conversion), each
line adds signed area to the cells it crosses at four sub-rows per pixel, and the fill rule applies per sub-row. A band of four rows is
summed at once, only where lines cross it. Rows of
four pixels become strips: 4×4 tiles that are wholly inside become spans drawn with full coverage, and the rest copy
their coverage into an 8-bit strip texture read by the shader. Direct2D quantizes edge coverage to sixteenths, so the
strips differ from it by up to that much along edges.

A box shadow is drawn in one quad: across, the coverage of a blurred edge is the error function; in the rows of the
rounded corners, twelve samples of the gaussian sum the blurred rows. Under a transform that stretches the blur it is the shadow effect,
as on Direct2D (`src/draw/box_shadow`).

The pixel shader takes coverage from the shape: exact per axis for rectangles, from a signed distance and its screen
derivative for curves, multiplied by the clip's. Gradient stops live in a float texture, 64 to a row, a gradient in as
many rows as it needs, and are interpolated in the shader premultiplied in sRGB, as CSS and Chrome do (Direct2D
interpolates straight alpha and softens hard stops over a pixel). A pattern paint samples its bitmap with bilinear or
nearest filtering and clamp, wrap or mirror per axis; other interpolations sample bilinearly. The copy, add, min and
max primitive blends have pipelines of their own; copy replaces the target where the paint is transparent, as
Direct2D does, and min adds the uncovered part to the colour so the target stays there. Bitmaps are B8G8R8A8
textures; a `cpu_read` bitmap is a readback buffer. A recording is drawn once into a texture as large as what it
reaches, found by drawing it first into a context that only collects bounds.

A bitmap drawn with cubic interpolation under a scale and translation is resampled into a scratch texture first, one
pass per axis, with the Catmull-Rom kernel Direct2D uses; high quality cubic widens the kernel by the scale when the
image gets smaller, up to 64 times. Under a turn a cubic image samples bilinearly.

A gradient mesh is a grid of cells per Coons patch, each cell in the colour at its middle and covering every pixel it
touches, so cells meet without gaps: enough cells that the colour changes by about two levels from one to the next.
Direct2D's own mesh is 1-3 levels off the exact colours, the cells under one.

A layer is a texture as large as the target, cleared (or copied from the target with `from_background`) where the
layer can change anything. Popping it multiplies the texture by an opacity paint other than a solid colour (a pipeline
that keeps the target times the paint's alpha), then draws it back with the layer's opacity, its mask rasterized into
strips like a path. An aliased mask counts a pixel when half of it is covered. Content bounds under a turn clip as a
mask of their rectangle.

`create_effect` gives an effect that keeps its settings and inputs. `draw_image` of an effect runs the graph on the GPU, one pass of `filter.hlsl` per step into scratch textures, then draws the
result: blurs as two passes of a gaussian to three sigma (a hard border goes on with the edge pixels past the edge, as
Direct2D's does), shadows as a blur of alpha tinted with the colour, colour matrices on straight colours, transforms
with bilinear or nearest sampling, Porter-Duff composites, `mask_invert` (the target inverted times the image, as
Direct2D does), W3C blends, dissolve (a hash of the pixel against the image's alpha) and alpha masks. A blur over 256 pixels a side
first averages boxes of an odd width n and then samples the gaussian every n pixels, which follows it to about 1%;
Direct2D shrinks such blurs and is about two levels off. Crops and whole-pixel moves only change where the result is
read from; any other image transform resamples it. An image drawn in a Porter-Duff mode the blend state can't do is
composited with the target in a filter pass, over the clip for the modes that clear what the image doesn't cover. An
image under a transform other than a whole-pixel move is a quad sampling its texture; other than `source_over` it
draws nothing.

Glyph runs under a scale and translation become a quad per glyph from an atlas texture. Each missing glyph is a
DirectWrite coverage mask, written into the atlas at the phase Direct2D would place the glyph at. Where DirectWrite's
recommended rendering mode for the font and size is `NATURAL_SYMMETRIC`, that is quarters of a pixel both ways in
grayscale, sixths across and fifths down with ClearType; below that size, eighths (sixths with ClearType) across and
whole pixels down. Aliased glyphs take whole pixels. The shader adds the system's contrast and gamma correction as Direct2D does, both measured from Direct2D's
output: the contrast fades from full at a text lightness (0.30 r + 0.59 g + 0.11 b) of 0.5 to none at 0.75, and the
gamma correction is a curve in the coverage and the colour's intensity with coefficients fitted per system gamma from
1.0 to 2.2. ClearType leaves a weight per colour channel through dual-source blending. Each glyph is blended on its
own, so where neighbours' edges share a pixel the result differs a little from Direct2D's, which adds up a run's
coverage first. The atlas starts at 512 px and grows up to 2048 px; a full atlas is replaced by a new one, and a run
larger than the atlas is drawn as masks.

Turned, skewed or mirrored glyphs and glyphs with a pattern paint are masks from DirectWrite's glyph run analysis under
the whole transform, written into the strip texture in bands of four rows. Text with a gradient or pattern paint keeps
the glyph masks and takes its colour per pixel from the paint, as Direct2D does. Colour fonts are split into their
layers, each drawn as a run of its own. Glyphs larger than 160 px and text with standard antialiasing fill the glyph
outlines. Text layouts are drawn as their glyph runs and the rectangles of their underlines and strikethroughs.

A window surface draws into an opaque frame texture. `present` draws the frame and the overlay into the back buffer of
a plain swap chain (flip discard, buffers larger than the window by the margin) and presents it; on Direct3D 12 and
Vulkan the buffers are the window's size and the frame is copied into them. GDI device contexts
(`create_dc_target`) and `paint_pixels` are drawn by the cpu device.

## Drawing in software

The cpu device draws into `pixmap`s of premultiplied BGRA memory with the same rasterizer as the gpu device. Clips are
rectangles of whole device pixels; a clip under a rotation or a layer is an offscreen pixmap, and the part that was drawn
to is blended back with its mask and opacity. Solid colours, gradients and pictures are blended four pixels at a time in
16-bit integers. Glyphs are masks from DirectWrite's glyph run analysis at the phases Direct2D places them at, blended
with the gpu device's contrast and gamma and coloured per pixel by the paint; colour fonts are split into their layers,
and text over 160 px fills the glyph outlines. Cubic images are resampled as on the GPU.
Effects run on pixmaps with SSE2, an effect with several users once per drawing. A blur up to a sigma of 2.5 is a gaussian
to three sigma; a larger one is four box averages with fractional ends and the variance of that gaussian, at a cost
independent of sigma. Dilate and erode double their windows up to the radius. `record` draws into a pixmap as large as
what was drawn, and a window surface presents with `SetDIBitsToDevice`.

## Direct3D 12 and Vulkan

The Direct3D 12 and Vulkan devices are made on the GPU the Direct3D 11 one would pick (`gpu::display` by default, or
`adapter_luid`): Vulkan finds it by the LUID in [`VkPhysicalDeviceIDProperties`](https://registry.khronos.org/vulkan/specs/latest/man/html/VkPhysicalDeviceIDProperties.html). A GPU without that LUID, or without
what the options ask, is passed over for the next: discrete or integrated by `choice`, the CPU's last.

A Direct3D 12 surface is a DXGI swap chain on the device's direct queue, so it can be a composition swap chain like the
Direct3D 11 one. A Vulkan surface is a [`VkSwapchainKHR`](https://registry.khronos.org/vulkan/specs/latest/man/html/VkSwapchainKHR.html) on the window itself: Vulkan has no DirectComposition, so there
is no transparent backdrop under it. It makes its swap chain again by itself at the next `acquire` when the size or
the present mode changed or the driver says it is out of date, and counts it in `generation()`.

## Device loss

`present` returns `lost` when the driver removed or reset the device (an update, a TDR, a GPU switch). Everything made
on that device is dead: drop the surfaces, make a new device (or adopt the renderer's new one), and make new
surfaces. `device::removed()` checks without presenting. The Direct3D 12 device has `removed()` too; a Vulkan
surface's `acquire` and `present` return `lost` and set `device::lost()`.

## The GPU backends

Each backend keeps its pipelines by a key of their description, its samplers by their description, and binds only what
changed since the last draw. A program's `set_constants` copies the bytes at once, so the draws recorded before keep
theirs.

- **Direct3D 11** records into the immediate context. Constant buffers are dynamic buffers per slot and size, written
  with `WRITE_DISCARD`. A clear inside a rectangle and a depth resolve are full-screen passes of the backend's own
  shaders.
- **Direct3D 12** records one command list a frame with `frame_latency` frames in flight. Buffer and texture writes are copies from
  an upload ring, in order with the draws. Each resource knows the state the list leaves it in and gets a barrier when
  a use needs another. One root signature serves every shader: `b0`..`b13` as root constant buffers (all bound, since
  reflection doesn't list every slot a shader reads), `t0`..`t31` as a table copied into a shader-visible ring when
  the textures change, and each stage's 16 samplers as a table kept by what it holds. Units a shader reads with
  nothing bound get null views of the shape it declares.
- **Vulkan** records with dynamic rendering (Vulkan 1.3). `copy_from` submits what was recorded so far before it
  acquires the swap chain image, so only the copy into the image waits for it. Memory comes from 64 MB blocks (`memory_block`), of which an
  emptied one goes back to the driver when another is empty too; constants and uploads from a ring of
  host-visible chunks per frame. Each draw writes a descriptor set of set 0 from per-frame pools (256 sets, each next one twice as large up to 4096), reused while the
  bindings stay the same. Units with nothing bound read 1x1 images of zeros of the declared shape; inputs no stream
  feeds read a (0, 0, 0, 1) vertex buffer. `copy_from` blits the frame into the swap chain image, turning rows over
  by swapping the source offsets. Textures of Direct3D 11 are imported as `D3D11_TEXTURE` memory and its fences as
  timeline semaphores; `acquire` and `release` change the owner between `VK_QUEUE_FAMILY_EXTERNAL` and the queue. The
  validation layer starts an imported image in `UNDEFINED` and reports each one's first `acquire` (it comes in `GENERAL`).

`device::share` makes a second device on the same native device and queue, with its own command list, allocators,
upload ring, descriptors and pipelines, so each records on its own thread without a lock around a frame. Submissions
to the queue are locked; their order is the order the GPU runs them in, so no fence is needed between the two.
`publish` submits everything recorded with the texture's move to the sampled state last, and `view_of` gives the other
device a texture that its commands only sample and never transition.

`draw::device::use_device` draws through such a shared device. It starts a new generation, and drawing makes no Direct3D
11 device until a video frame or a window surface asks for one. A `shared_picture` copies the changed rectangles of a
finished bitmap into the published texture in one submission, so the program samples whole pictures only.

Next: [Testing](05-testing.md).
