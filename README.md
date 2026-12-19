# YurbaDisplay

Win32 windows, Direct3D 11, Direct3D 12 and Vulkan devices and swap chains, 2D drawing, and one GPU interface over the
three APIs, for Windows programs

[Documentation](docs/index.md) ⋅ [Getting started](docs/01-start.md) ⋅ [Building](docs/02-building.md) ⋅ [API](docs/03-api.md) ⋅ [Drawing](docs/06-draw.md) ⋅ [GPU](docs/07-gpu.md)

```cpp
#include <yurba/display/window.h>
#include <yurba/display/d3d11.h>
namespace display = yurba::display;

struct events : display::window_events
{
    display::d3d11::surface* surface = nullptr;
    void on_resize(display::window&, int w, int h, float) override { if(surface) surface->resize(w, h); }
};

events ev;
auto win = display::window::create({.title = L"Hello", .frame = false, .background = display::backdrop::mica}, &ev);
auto dev = display::d3d11::device::create();
auto surface = display::d3d11::surface::create(dev, win->hwnd(), win->width(), win->height(), {.transparent = win->transparent()});
ev.surface = surface.get();
// draw into surface->back_buffer(), then surface->present()
```

## What it has

- **Windows**: created in DIPs on the monitor under the cursor, follow DPI changes, frameless with resize edges and a
  caption you place (`on_hit_test`), maximized frameless windows that stay inside the monitor, Mica, acrylic and
  transparent backdrops, a dark or light title bar that follows the system, a frame without a title bar for a program
  that draws its own, a background colour until the first frame, a kept aspect ratio while resizing, borderless full
  screen (also from maximized), a callback that keeps drawing while Windows runs its own loop for a move or a resize,
  child windows, a hidden, confined or locked cursor with raw mouse movement for games, no open and close animations.
- **Popups and message windows**: owned popups for menus, tooltips and bubbles that are never activated, can let the
  mouse through and show a layered picture; cloaked stand-in windows; message-only windows for posted work and timers.
- **Monitors**: every monitor with its exact refresh rate, HDR state, SDR white level and luminance; an event when the
  window moves to another monitor or a monitor's mode changes.
- **The device**: Direct3D 11 with BGRA (for Direct2D) on the GPU that actually drives the screen (on a hybrid
  laptop, the integrated one, found through the display driver), on a given adapter, or the low-power, high-performance
  or default one;
  WARP as the last resort; video support and multithread protection when asked; a frame of latency instead of three;
  `Trim` for when nothing is on screen. A device made elsewhere can be adopted together with the lock that guards its
  immediate context.
- **Surfaces**: a flip-model swap chain in a DirectComposition visual (alpha, no redirection bitmap), in the window
  itself, or in a composition surface handle from another process; buffers larger than the window without
  stretching; a frame latency waitable object; SDR, 10-bit, HDR10 and scRGB colour modes with HDR metadata; resized
  in place, presented as is or from a copy of a texture, with device loss told apart from other failures.
- **Pictures** (`yurba/display/image.h`): files and memory read through Windows Imaging Component into straight or
  premultiplied RGBA/BGRA, RGB, 8- and 16-bit grey, or straight into the caller's memory; PNG and JPEG written.
- **Direct3D 12 and Vulkan** (`yurba/display/d3d12.h`, `yurba/display/vulkan.h`): a device on the same GPU the
  Direct3D 11 one picks, with its queue (and, for Direct3D 12, a fence); swap chains in a window, resized and presented,
  with device loss reported. Vulkan is loaded at run time, so a computer without a Vulkan driver only gets no device.
- **Drawing** (`yurba/display/draw.h`): 2D shapes, gradients and patterns, bitmaps, image effects, DirectWrite text,
  clips and layers, drawn by Direct2D, by shaders on Direct3D 11, Direct3D 12 or Vulkan, or in software (`YURBA_DRAW`); one Direct3D 11 device
  per process that video decoders share; a lost device made
  again under a new generation; video frames drawn as bitmaps; a window's frame presented through a swap chain,
  scrolled in place, with a margin for a growing window.
- **GPU** (`yurba/display/gpu/device.h`): one interface for Direct3D 11, Direct3D 12 and Vulkan: buffers, textures,
  samplers, pipelines with their state baked in, commands recorded in order, timers and swap chains; DXBC or SPIR-V
  shaders with one binding model, and SPIR-V reflection.

Each part is a header and a CMake target of its own: `yurba-display` (windows, monitors, GPU choice), `yurba-display-d3d11`,
`yurba-display-image`, `yurba-display-d3d12`, `yurba-display-vulkan`, `yurba-display-draw` and `yurba-display-gpu`. A program links only the APIs it draws with.

## Build and test

```
cmake --preset x64-release
cmake --build --preset x64-release
dist\x64-release\display_test.exe
```
