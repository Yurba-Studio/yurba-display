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
src/d2d/                 shared: the process's device and factories; video: frames as textures; window_surface
src/d3d12/               device, surface
src/vulkan/              loader (vulkan-1.dll and the function table), device, surface; internal.h is what they share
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
shadow. The resize edges are answered by the library; the caption is the program's (`on_hit_test`).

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

## Direct2D

`d2d::shared` makes its device on first use, on the adapter that drives the primary monitor: on a laptop's own screen
that is the integrated GPU, and the discrete one's driver stays out of the process. `prefer_adapter(luid)` or
`YURBA_DISPLAY_GPU` picks another. Without a usable GPU, or with `YURBA_DISPLAY_D2D=warp`, drawing uses WARP. The
device has video support, so Media Foundation's decoders can use it, and is protected for use from several threads.
Its frame latency is left as DXGI sets it; each swap chain sets its own.

A lost device (`D2DERR_RECREATE_TARGET`, a driver reset) is made again and `generation()` changes. Every GPU resource
is tagged with the generation it was made in, and resources of an older one are never used.

A video frame is a texture of its source; whoever draws it makes a Direct2D bitmap from it once and hands it back
(`keep_view`), so a frame costs no new bitmap while the texture stays the same.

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
| `YURBA_DISPLAY_D2D_DEBUG` | Direct2D debug layer messages (debug builds) |
| `YURBA_DISPLAY_D2D_LOG=<file>` | Swap-chain failures |
| `YURBA_DISPLAY_SWAP_MARGIN=<px>` | Extra swap-chain size while a window grows (default 160, at most 1000) |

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

Next: [Testing](05-testing.md).
