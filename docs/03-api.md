# API

Namespace `yurba::display`. Windows and the helpers are in `yurba/display/window.h` and `yurba/display/gpu.h`; each
graphics API has its own header and namespace: `d3d11`, `d2d`, `d3d12`, `vulkan`. All calls are made on the thread that
created the window, except where a section says otherwise.

## `d3d11::device`

`yurba/display/d3d11.h`. A Direct3D 11 device with its DXGI factory and a DirectComposition device. Held by `std::shared_ptr`: every surface
keeps its device alive.

| Member | What it does |
| --- | --- |
| `static create(const options&)` / `create()` | Makes a device of its own. Null if none could be made. |
| `static adopt(ID3D11Device*, enter, leave, max_frame_latency = 1)` | Wraps a device made elsewhere and takes a reference to it. `enter` and `leave` are called around every use of the immediate context by the library. |
| `d3d()`, `context()`, `factory()` | The device, its immediate context, its DXGI factory ([`IDXGIFactory2`](https://learn.microsoft.com/en-us/windows/win32/api/dxgi1_2/nn-dxgi1_2-idxgifactory2)). |
| `composition()` | The DirectComposition device, made on first use; null if it can't be made. |
| `adapter_luid()` | The adapter's LUID, `(HighPart << 32) \| LowPart`. |
| `warp()` | A [WARP](https://learn.microsoft.com/en-us/windows/win32/direct3darticles/directx-warp) device: no hardware one could be made, or `force_warp`. |
| `removed()` | The driver removed or reset the device: make a new one and new surfaces on it. |
| `trim()` | [`IDXGIDevice3::Trim`](https://learn.microsoft.com/en-us/windows/win32/api/dxgi1_3/nf-dxgi1_3-idxgidevice3-trim) under the lock: gives the driver back what it can rebuild. For when nothing is on screen. |

`device::options`:

| Field | Default | Meaning |
| --- | --- | --- |
| `adapter_luid` | 0 | Tried first; 0 or an adapter that isn't there (or is a software one): `choice` decides. |
| `choice` | `gpu::display` | `display::gpu`, shared by all three APIs. `display`: the GPU that drives the primary monitor (`display_adapter_luid()`), else the minimum-power one. `low_power`: DXGI's minimum-power GPU. `high_performance`: DXGI's high-performance GPU (the discrete one of a hybrid laptop), for games. `system_default`: DXGI's default adapter. |
| `allow_warp` | `true` | WARP (the CPU rasterizer) when no hardware device can be made. |
| `force_warp` | `false` | WARP only: tests, or a driver that draws wrongly. |
| `video` | `false` | [`D3D11_CREATE_DEVICE_VIDEO_SUPPORT`](https://learn.microsoft.com/en-us/windows/win32/api/d3d11/ne-d3d11-d3d11_create_device_flag), for Media Foundation's decoders; made without it where the driver refuses. |
| `multithread_protected` | `false` | [`ID3D10Multithread::SetMultithreadProtected`](https://learn.microsoft.com/en-us/windows/win32/api/d3d10/nf-d3d10-id3d10multithread-setmultithreadprotected): the immediate context is used from several threads. |
| `max_frame_latency` | 1 | Frames the CPU may queue ahead ([`SetMaximumFrameLatency`](https://learn.microsoft.com/en-us/windows/win32/api/dxgi/nf-dxgi-idxgidevice1-setmaximumframelatency)); 1 shows input sooner than the default 3; 0 leaves DXGI's default. |

With the environment variable `YURBA_D3D_DEBUG=1` the device is made with the Direct3D debug layer ([`D3D11_CREATE_DEVICE_DEBUG`](https://learn.microsoft.com/en-us/windows/win32/direct3d11/overviews-direct3d-11-devices-layers)) where it is installed (the Graphics Tools optional feature), and without it where it isn't. Its messages go to the debugger and to [`ID3D11InfoQueue`](https://learn.microsoft.com/en-us/windows/win32/api/d3d11sdklayers/nn-d3d11sdklayers-id3d11infoqueue).

When the chosen adapter fails, the default hardware adapter is tried, then WARP. The device is made with
[`D3D11_CREATE_DEVICE_BGRA_SUPPORT`](https://learn.microsoft.com/en-us/windows/win32/api/d3d11/ne-d3d11-d3d11_create_device_flag), so Direct2D can draw on it, at feature level 11.1 down to 9.3.

### `d3d11::device::lock`

```cpp
{
    display::d3d11::device::lock l(*dev);
    dev->context()->CopyResource(dst, src);
}
```

Calls the device's `enter` and `leave` (nothing for a device of its own). Take it around your own uses of the
immediate context when the device was adopted from code that draws on other threads. The library takes it itself in
`surface::resize`, `present`, `present_copy` and `device::trim`. Whether it may be taken again on the same thread is up
to `enter` and `leave`.

## `d3d11::surface`

A flip-model swap chain shown in a window: [`B8G8R8A8_UNORM`](https://learn.microsoft.com/en-us/windows/win32/api/dxgiformat/ne-dxgiformat-dxgi_format), or the format of another [colour mode](#colour-modes). Held
by `std::unique_ptr`.

| Member | What it does |
| --- | --- |
| `static create(device, hwnd, width, height, const surface_options&)` | Makes the swap chain, in device pixels. Null if it couldn't be made. |
| `resize(width, height)` | Resizes the buffers; nothing if the size is the same. `false`: the device is lost or the call failed. |
| `width()`, `height()` | The buffers' size. |
| `back_buffer()` | The texture to draw into; valid until the next `present` or `resize`. |
| `present(sync_interval = 1)` | Presents; 1 waits for the display's next refresh, 0 doesn't wait. |
| `present_copy(texture, sync_interval = 1)` | Copies a texture of the surface's size into the back buffer and presents, in one lock. |
| `owner()` | The device. |
| `swap_chain()` | The [`IDXGISwapChain1`](https://learn.microsoft.com/en-us/windows/win32/api/dxgi1_2/nn-dxgi1_2-idxgiswapchain1), for what the library doesn't cover (frame statistics, the containing output). |
| `stretched()` | `no_scaling` was asked for and the driver lacks it: the buffers are stretched to the window, so size them to it. |
| `tearing()` | `present(0)` tears: `allow_tearing` was asked for and the display allows it. |
| `frame_wait()` | The frame latency waitable object (`waitable_latency`), signalled when a frame may be drawn; null without one. The surface closes it. |
| `set_color(color_mode)`, `color()`, `format()` | Remakes the buffers for another colour mode; `false` keeps the old one. The mode and its DXGI format. |
| `set_hdr_metadata(hdr_metadata)` | The content's brightness, for the monitor's tone mapping ([`SetHDRMetaData`](https://learn.microsoft.com/en-us/windows/win32/api/dxgi1_5/nf-dxgi1_5-idxgiswapchain4-sethdrmetadata)). |

`present` and `present_copy` return `present_result::ok`, `lost` (the device is gone: make a new device and a new
surface) or `failed`.

`d3d11::surface_options`:

| Field | Default | Meaning |
| --- | --- | --- |
| `transparent` | `false` | Premultiplied alpha: what is under the window shows through. Pass `window::transparent()`. |
| `composition` | `true` | A DirectComposition swap chain. `false`: an ordinary swap chain of the window ([`CreateSwapChainForHwnd`](https://learn.microsoft.com/en-us/windows/win32/api/dxgi1_2/nf-dxgi1_2-idxgifactory2-createswapchainforhwnd)), for a window created with `no_redirection = false`. |
| `buffers` | 2 | Buffers in the chain, at least 2. |
| `discard` | `false` | [`FLIP_DISCARD`](https://learn.microsoft.com/en-us/windows/win32/api/dxgi/ne-dxgi-dxgi_swap_effect) instead of [`FLIP_SEQUENTIAL`](https://learn.microsoft.com/en-us/windows/win32/api/dxgi/ne-dxgi-dxgi_swap_effect): the back buffer keeps nothing, every frame is drawn whole. |
| `no_scaling` | `false` | A window or handle swap chain whose buffers are not stretched ([`DXGI_SCALING_NONE`](https://learn.microsoft.com/en-us/windows/win32/api/dxgi1_2/ne-dxgi1_2-dxgi_scaling)): buffers larger than the window, resized only when it outgrows them. Falls back to stretching (`stretched()`). |
| `waitable_latency` | 0 | A frame latency waitable object with this many frames (`frame_wait()`); 0: none. |
| `allow_tearing` | `false` | A window swap chain: `present(0)` tears where the display allows it (`tearing()`), for a program that draws as fast as it can or on a variable refresh rate monitor. Without it a visible window's `present(0)` still waits for the compositor, at the monitor's refresh rate. |
| `color` | `sdr` | The [colour mode](#colour-modes); `create` returns null if the swap chain can't show it. |
| `composition_surface` | null | A DirectComposition surface handle ([`DCompositionCreateSurfaceHandle`](https://learn.microsoft.com/en-us/windows/win32/api/dcomp/nf-dcomp-dcompositioncreatesurfacehandle), possibly made by another process and bound to a visual there): the swap chain is shown in it, and the window may be null. |

A composition surface has no alpha restriction and no redirection bitmap, so DWM can show Mica, acrylic or the desktop
behind it. A window surface can't be transparent; it is what a window with a GDI child or a capture tool that reads
the redirection bitmap needs. Alt+Enter does nothing to either: full screen is `window::set_fullscreen`.

## Colour modes

`color_mode` and `hdr_metadata` are in `gpu.h`; every surface takes them.

| Mode | Direct3D | Vulkan |
| --- | --- | --- |
| `sdr` | `B8G8R8A8_UNORM`, sRGB | `surface_options::format`, sRGB |
| `sdr10` | `R10G10B10A2_UNORM`, sRGB | `A2B10G10R10` or `A2R10G10B10`, sRGB |
| `hdr10` | `R10G10B10A2_UNORM`, BT.2020 with the PQ curve | the same formats, [`HDR10_ST2084`](https://registry.khronos.org/vulkan/specs/latest/man/html/VkColorSpaceKHR.html) |
| `scrgb` | `R16G16B16A16_FLOAT`, linear BT.709 | `R16G16B16A16_SFLOAT`, [`EXTENDED_SRGB_LINEAR`](https://registry.khronos.org/vulkan/specs/latest/man/html/VkColorSpaceKHR.html) |

The Direct3D surfaces set the colour space with [`SetColorSpace1`](https://learn.microsoft.com/en-us/windows/win32/api/dxgi1_4/nf-dxgi1_4-idxgiswapchain3-setcolorspace1) after checking
[`CheckColorSpaceSupport`](https://learn.microsoft.com/en-us/windows/win32/api/dxgi1_4/nf-dxgi1_4-idxgiswapchain3-checkcolorspacesupport). In `scrgb`, 1.0 is SDR white
(`monitor_info::sdr_white` nits) and brighter values go above it. `hdr10` and `scrgb` are HDR on a monitor with HDR on
(`monitor_info::hdr_on`); elsewhere Windows maps them to SDR. A Vulkan surface offers the HDR modes only where the
driver lists them ([`VK_EXT_swapchain_colorspace`](https://registry.khronos.org/vulkan/specs/latest/man/html/VK_EXT_swapchain_colorspace.html), turned on by the device where it exists).

`hdr_metadata` fields, in nits: `max_luminance` (1000) and `min_luminance` (0.001) of the mastering display,
`max_content_light` (1000) for the brightest pixel and `max_frame_average` (400) for the brightest frame on average.
The primaries are BT.2020 ([`DXGI_HDR_METADATA_HDR10`](https://learn.microsoft.com/en-us/windows/win32/api/dxgi1_5/ns-dxgi1_5-dxgi_hdr_metadata_hdr10)).

## `window`

A Win32 window: an application window, with `popup` a menu, tooltip or bubble, with `parent` a child window. Held by
`std::unique_ptr`; the destructor destroys the HWND if it is still there.

| Member | What it does |
| --- | --- |
| `static create(const window_options&, window_events*)` | Makes the window, hidden. Null if it couldn't be made. `events` may be null and must outlive the window. The window object may be deleted inside one of its own callbacks. |
| `hwnd()` | The handle; null after [`WM_NCDESTROY`](https://learn.microsoft.com/en-us/windows/win32/winmsg/wm-ncdestroy). |
| `alive()` | The HWND is still there. |
| `options()` | The options it was made with, as changed since (`set_min_size`, `set_theme`, `set_title`). |
| `width()`, `height()`, `scale()` | The client area in device pixels; DPI / 96. |
| `transparent()` | The backdrop wants an alpha surface. |
| `state()` | `"normal"`, `"maximized"`, `"minimized"` or `"fullscreen"`. |
| `set_fullscreen(bool)`, `fullscreen()` | Borderless full screen on the window's monitor, and back to where it was. A maximized window is restored first and maximized again after: left maximized, Windows would still fit it to the work area. |
| `set_size(w, h)` | The client area, in DIPs. |
| `set_min_size(w, h)` | The smallest client area, in DIPs. |
| `center()` | Centres the window on its monitor's work area. |
| `set_always_on_top(bool)`, `set_theme(title_theme)`, `set_title(std::wstring)` | |
| `set_background_color(rgb)` | As `window_options::background_color`; repaints. |
| `set_aspect_ratio(ratio)` | As `window_options::aspect_ratio`, from the next resize on. |
| `set_cursor_mode(cursor_mode)`, `cursor()` | What the mouse cursor does over the window; see below. |
| `monitor()` | The monitor that has most of the window. |
| `present_layered(source, pos, size, alpha = 255)` | A `layered` window's content: `size` pixels of `source` (a memory DC with a premultiplied 32-bit bitmap) at `pos` (screen pixels), faded by `alpha` ([`UpdateLayeredWindow`](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-updatelayeredwindow)). False if Windows refused it. |
| `destroy()` | Destroys the HWND. |
| `release()` | Lets the HWND go and returns it: it stays without the object (until the program destroys it or the process ends), its messages get the default processing, and no more events are called. |

Show the window with [`ShowWindow`](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-showwindow) once its first frame is presented, so it never shows an empty frame.

`cursor_mode`:

| Mode | Over the window |
| --- | --- |
| `normal` | The program's cursor. |
| `hidden` | No cursor over the client area. |
| `confined` | The cursor can't leave the client area ([`ClipCursor`](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-clipcursor)) while the window is active. |
| `locked` | Hidden and held still in the middle of the client area while the window is active; mouse movement comes as `on_mouse_delta` from [raw input](https://learn.microsoft.com/en-us/windows/win32/inputdev/raw-input), without pointer acceleration. Leaving the mode puts the cursor back where it was. |

The cursor is let go while the window is inactive, minimized, or moved or resized by the user, and held again after.
Raw mouse input is registered for the process, so one window at a time can be `locked`.

`window_options`:

| Field | Default | Meaning |
| --- | --- | --- |
| `title` | empty | The title (taskbar, Alt+Tab, the title bar of a framed window). |
| `width`, `height` | 800, 600 | The client area, in DIPs. Limited to the monitor's work area. Both 0: Windows picks the size and the place ([`CW_USEDEFAULT`](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-createwindowexw)). |
| `min_width`, `min_height` | 0 | The smallest client area, in DIPs. |
| `x`, `y` | `INT32_MIN` | The outer top-left in screen pixels; `INT32_MIN`: centred on the monitor under the cursor. |
| `frame` | `true` | `false`: no title bar or borders. The edges still resize, and `on_hit_test` says where the caption is. |
| `caption` | `true` | With a frame, `false` takes off only the title bar: the sides and the bottom keep the frame (resizing, DWM's shadow), the client area's top rows resize from the top edge, and the rest goes to `on_hit_test` (the program draws its own title bar). A maximized window's client area stays on the monitor. |
| `resizable` | `true` | |
| `taskbar` | `true` | `false`: a tool window, not on the taskbar. |
| `always_on_top` | `false` | |
| `background` | `none` | [`mica`](https://learn.microsoft.com/en-us/windows/win32/api/dwmapi/ne-dwmapi-dwm_systembackdrop_type), [`acrylic`](https://learn.microsoft.com/en-us/windows/win32/api/dwmapi/ne-dwmapi-dwm_systembackdrop_type) (Windows 11) or `transparent` (frameless windows only; a framed one gets `none`). |
| `theme` | `system` | The title bar's colours: `system`, `light` or `dark`. `system` follows the Windows setting as it changes. |
| `no_redirection` | `true` | [`WS_EX_NOREDIRECTIONBITMAP`](https://learn.microsoft.com/en-us/windows/win32/winmsg/extended-window-styles): for windows whose content is a composition surface only. |
| `background_color` | -1 | `0xRRGGBB` painted with GDI where the content doesn't cover the client area yet (child windows not placed, no first frame); -1: nothing. Needs `no_redirection` false. |
| `corner` | `system` | DWM's corners on Windows 11: `system`, `round`, `round_small` or `square`. |
| `aspect_ratio` | 0 | The client area's width / height, kept while the user resizes the window ([`WM_SIZING`](https://learn.microsoft.com/en-us/windows/win32/winmsg/wm-sizing)); 0: free. |
| `maximizable` | `true` | `false`: no maximize box, and double-clicking the caption does nothing. |
| `popup` | `false` | A popup: [`WS_POPUP`](https://learn.microsoft.com/en-us/windows/win32/winmsg/window-styles), no frame, no resizing, no backdrop or DPI handling. `x`, `y` (`INT32_MIN`: 0) and `width`, `height` are screen and device pixels as given; the program places it. |
| `owner` | null | The owner window: an owned window stays above it, and is hidden and destroyed with it. |
| `activate` | `true` | `false`: [`WS_EX_NOACTIVATE`](https://learn.microsoft.com/en-us/windows/win32/winmsg/extended-window-styles), and [`WM_MOUSEACTIVATE`](https://learn.microsoft.com/en-us/windows/win32/inputdev/wm-mouseactivate) answers [`MA_NOACTIVATE`](https://learn.microsoft.com/en-us/windows/win32/inputdev/wm-mouseactivate), so not even a click activates it. |
| `click_through` | `false` | The mouse goes through to what is under the window ([`WS_EX_TRANSPARENT`](https://learn.microsoft.com/en-us/windows/win32/winmsg/extended-window-styles), [`HTTRANSPARENT`](https://learn.microsoft.com/en-us/windows/win32/inputdev/wm-nchittest)). |
| `layered` | `false` | [`WS_EX_LAYERED`](https://learn.microsoft.com/en-us/windows/win32/winmsg/extended-window-styles): the content comes from `present_layered()`. Needs `no_redirection` false. |
| `parent` | null | A child window ([`WS_CHILD`](https://learn.microsoft.com/en-us/windows/win32/winmsg/window-styles)) in this window's client area: `x`, `y` (`INT32_MIN`: 0), `width` and `height` in its pixels, no frame, backdrop or DPI handling. `on_message` sees its messages first. |
| `animations` | `true` | `false`: no animation when the window opens, closes, minimizes or restores ([`DWMWA_TRANSITIONS_FORCEDISABLED`](https://learn.microsoft.com/en-us/windows/win32/api/dwmapi/ne-dwmapi-dwmwindowattribute)). |
| `cloaked` | `false` | DWM shows nothing of it although it is visible ([`DWMWA_CLOAK`](https://learn.microsoft.com/en-us/windows/win32/api/dwmapi/ne-dwmapi-dwmwindowattribute)): a window that only owns a swap chain or composition surface shown elsewhere. |
| `class_name` | `L"YurbaDisplayWindow"` | The window class, registered on first use with the exe's first icon. A class registered before keeps the two options below as they were. |
| `double_clicks` | `false` | [`CS_DBLCLKS`](https://learn.microsoft.com/en-us/windows/win32/winmsg/window-class-styles): [`WM_LBUTTONDBLCLK`](https://learn.microsoft.com/en-us/windows/win32/inputdev/wm-lbuttondblclk) and the others. |
| `arrow_cursor` | `false` | The arrow over the client area; `false`: none, the program answers [`WM_SETCURSOR`](https://learn.microsoft.com/en-us/windows/win32/menurc/wm-setcursor). |

## `window_events`

Called on the window's thread. Every member has a default that does nothing (or the default processing).

| Member | When |
| --- | --- |
| `on_resize(window&, width, height, scale)` | The client area changed size (device pixels), or only the DPI did. Not while minimized. Resize the surface here. |
| `on_minimize(window&)` | The window was minimized. |
| `on_state(window&)` | After every [`WM_SIZE`](https://learn.microsoft.com/en-us/windows/win32/winmsg/wm-size) and full-screen change: read `window::state()`. May come with no change. |
| `on_hit_test(window&, x, y)` | A point of the client area (device pixels, client coordinates): return [`HTCLIENT`](https://learn.microsoft.com/en-us/windows/win32/inputdev/wm-nchittest), [`HTCAPTION`](https://learn.microsoft.com/en-us/windows/win32/inputdev/wm-nchittest) where dragging should move the window, or another `HT*` value. Frame edges and caption buttons of a framed window are answered before this. |
| `on_size_move_tick(window&)` | Every 16 ms while Windows runs its own loop for a move or a resize; draw here, or the content freezes until the mouse is released. |
| `on_monitor(window&)` | The window moved to another monitor, or a monitor changed its mode, refresh rate or HDR setting ([`WM_DISPLAYCHANGE`](https://learn.microsoft.com/en-us/windows/win32/gdi/wm-displaychange)): read `monitor_of` again. |
| `on_mouse_delta(window&, dx, dy)` | Mouse movement in `cursor_mode::locked`, in the mouse's own units. |
| `on_message(window&, msg, wp, lp, handled)` | Every message the library doesn't handle, and `WM_NCDESTROY`; every message of a child window, before the library's own handling, which it skips when `handled` is set. Set `handled` to return your value; leave it to get [`DefWindowProc`](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-defwindowprocw). |
| `on_destroy(window&)` | [`WM_DESTROY`](https://learn.microsoft.com/en-us/windows/win32/winmsg/wm-destroy); the HWND is still valid. |

Messages the library answers itself: [`WM_NCCALCSIZE`](https://learn.microsoft.com/en-us/windows/win32/winmsg/wm-nccalcsize) (frameless or without a title bar), [`WM_NCHITTEST`](https://learn.microsoft.com/en-us/windows/win32/inputdev/wm-nchittest), [`WM_GETMINMAXINFO`](https://learn.microsoft.com/en-us/windows/win32/winmsg/wm-getminmaxinfo) (with a minimum size), `WM_SIZE`,
`WM_SIZING` (with an aspect ratio), `WM_MOUSEACTIVATE` (with `activate` false), [`WM_DPICHANGED`](https://learn.microsoft.com/en-us/windows/win32/hidpi/wm-dpichanged) (not for a popup), its own [`WM_TIMER`](https://learn.microsoft.com/en-us/windows/win32/winmsg/wm-timer), [`WM_ERASEBKGND`](https://learn.microsoft.com/en-us/windows/win32/winmsg/wm-erasebkgnd), [`WM_PAINT`](https://learn.microsoft.com/en-us/windows/win32/gdi/wm-paint) and `WM_DESTROY`. [`WM_ENTERSIZEMOVE`](https://learn.microsoft.com/en-us/windows/win32/winmsg/wm-entersizemove) and
[`WM_EXITSIZEMOVE`](https://learn.microsoft.com/en-us/windows/win32/winmsg/wm-exitsizemove) (they start and stop the timer) and [`WM_SETTINGCHANGE`](https://learn.microsoft.com/en-us/windows/win32/winmsg/wm-settingchange) (it updates the title bar's theme) then reach
`on_message` too, as do [`WM_ACTIVATE`](https://learn.microsoft.com/en-us/windows/win32/inputdev/wm-activate), [`WM_WINDOWPOSCHANGED`](https://learn.microsoft.com/en-us/windows/win32/winmsg/wm-windowposchanged), `WM_DISPLAYCHANGE` and [`WM_INPUT`](https://learn.microsoft.com/en-us/windows/win32/inputdev/wm-input), which the cursor modes and
`on_monitor` follow. [`WM_SETCURSOR`](https://learn.microsoft.com/en-us/windows/win32/menurc/wm-setcursor) over the client area is answered in the `hidden` and `locked` modes.

## `message_window`

A message-only window ([`HWND_MESSAGE`](https://learn.microsoft.com/en-us/windows/win32/winmsg/window-features#message-only-windows)): a target for [`PostMessage`](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-postmessagew), timers and notifications on the thread that made it.
That thread must run a message loop and is the one to destroy it. Held by `std::unique_ptr`; the destructor destroys
the HWND. It gets no broadcasts and [`FindWindow`](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-findwindoww) doesn't see it: for those, a hidden `popup` window.

| Member | What it does |
| --- | --- |
| `static create(handler, class_name = L"YurbaDisplayMessages")` | Makes the window. Null if it couldn't be made. The class is registered on first use and shared by every message window of that name. |
| `hwnd()` | The handle; null once it is destroyed. |
| `set_handler(handler)` | Changes what answers the messages; null: `DefWindowProc` for all. |

`handler` is `LRESULT(UINT msg, WPARAM wp, LPARAM lp, bool& handled)`: set `handled` to return its value; leave it to
get `DefWindowProc`.

## Monitors

`yurba/display/monitor.h`:

| Function | What it does |
| --- | --- |
| `monitors()` | Every monitor of the desktop, the primary first. |
| `monitor_of(HMONITOR)` | One monitor; null: the primary. |
| `monitor_of(HWND)` | The monitor that has most of the window. |

`monitor_info`:

| Field | Meaning |
| --- | --- |
| `handle`, `device` | The `HMONITOR` and the GDI device name (`\\.\DISPLAY1`). |
| `name` | As Windows Settings shows it; empty for some built-in screens. |
| `bounds`, `work` | The monitor and its work area (without the taskbar), in screen pixels. |
| `scale`, `primary` | DPI / 96; the primary monitor. |
| `refresh_rate` | Hz as the display path has it ([`QueryDisplayConfig`](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-querydisplayconfig)), e.g. 59.94; whole hertz where that is refused. |
| `bits_per_color` | Bits per colour channel of the signal. |
| `hdr_supported`, `hdr_on` | The monitor can show HDR; HDR is on in Windows for it. |
| `sdr_white` | Nits SDR white is shown at while HDR is on ([`DISPLAYCONFIG_SDR_WHITE_LEVEL`](https://learn.microsoft.com/en-us/windows/win32/api/wingdi/ns-wingdi-displayconfig_sdr_white_level)); 80 otherwise. |
| `max_luminance`, `max_full_frame_luminance`, `min_luminance` | Nits as the monitor reports them ([`DXGI_OUTPUT_DESC1`](https://learn.microsoft.com/en-us/windows/win32/api/dxgi1_6/ns-dxgi1_6-dxgi_output_desc1)); 0 if it doesn't. |
| `adapter_luid` | The GPU DXGI lists the monitor under (`display_adapter_luid` finds the one that drives it). |

## Helpers

`display_adapter_luid` and `tearing_supported` are in `gpu.h`, the others in `window.h`.

| Function | What it does |
| --- | --- |
| `tearing_supported()` | Window swap chains may tear when presented without vsync ([`DXGI_FEATURE_PRESENT_ALLOW_TEARING`](https://learn.microsoft.com/en-us/windows/win32/api/dxgi1_5/ne-dxgi1_5-dxgi_feature)): what lets a G-SYNC or FreeSync monitor follow the frame rate of a window or borderless full screen. |
| `display_adapter_luid(monitor = nullptr)` | The GPU that scans out a monitor (the primary one by default), as the display driver knows it ([`D3DKMTOpenAdapterFromGdiDisplayName`](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3dkmthk/nf-d3dkmthk-d3dkmtopenadapterfromgdidisplayname)); else the adapter whose DXGI output shows it; else the first with an output; 0 if none. |
| `system_dark()` | Windows uses the dark theme for apps. |
| `app_icon(size)` | The exe's first icon at that size, or the default application icon. |

## Direct2D

`yurba/display/d2d.h`, namespace `yurba::display::d2d`. Calls may come from any thread.

`shared::get()` is the process's device: one Direct3D 11 device with video support and multithread protection, a
multithreaded [Direct2D](https://learn.microsoft.com/en-us/windows/win32/direct2d/direct2d-portal) factory and device,
the shared [DirectWrite](https://learn.microsoft.com/en-us/windows/win32/directwrite/direct-write-portal) factory and a
[WIC](https://learn.microsoft.com/en-us/windows/win32/wic/-wic-lh) factory.

| Member | What it does |
| --- | --- |
| `prefer_adapter(luid)` | Before the device is made: a given GPU (a game's, so shared textures stay on one GPU) instead of the one that drives the primary monitor. |
| `adapter_luid()`, `is_warp()` | The GPU in use, `(HighPart << 32) \| LowPart`; [WARP](https://learn.microsoft.com/en-us/windows/win32/direct3darticles/directx-warp) because there is no GPU or `YURBA_DISPLAY_D2D=warp`. |
| `factory()`, `dwrite()`, `wic()` | The factories. |
| `device()`, `d3d_device()`, `d3d_device(&generation)` | References that keep a device alive if it is lost meanwhile; the last also gives its generation. |
| `generation()`, `generation_of(dc)`, `device_lost(generation)` | Changes when a lost device is made again; the generation a device context belongs to (0 if lost), the one to tag its resources with; called on `D2DERR_RECREATE_TARGET` or a lost swap chain. |
| `thread_context()`, `new_context(&generation)` | The calling thread's device context; a new one. Both draw in device pixels at 96 DPI with grayscale text. |
| `context_lock` | Holds the device's immediate context, which Direct2D uses on other threads ([`ID2D1Multithread`](https://learn.microsoft.com/en-us/windows/win32/api/d2d1_1/nn-d2d1_1-id2d1multithread)). |
| `max_bitmap_size()` | The largest bitmap side. |
| `trim(unused_ms)` | Direct2D drops cached textures unused that long, and the driver its temporary allocations. |
| `gpu_memory(local, non_local)` | The process's GPU memory; on an integrated GPU the local part is system memory. |
| `paint_pixels(pixels, w, h, draw)` | Draws over premultiplied BGRA pixels without a device, for a process that has none. |

A `video_source` shows video: `take_frame()` moves the newest frame into its texture, `current_frame()` returns it as
a `video_frame` (a BGRA texture on the shared device, its generation, and `view`), `drawn_at(w, h)` tells it the device
pixels it is drawn at and `canvas_reads()` that a canvas reads it. `frame_slot` keeps a source's frame: `set`,
`reset`, `upload(width, height, bgra, pitch)` for frames that come as pixels, `keep_view`. `frame_bitmap(dc,
generation, source)` gives the frame as a bitmap of `dc` and keeps it as the source's `view` until the texture
changes; `draw_frame(dc, generation, source, dst)` draws it into `dst` and reports the size.

`window_surface(hwnd)` keeps a window's picture in a frame bitmap and shows it through a flip-discard swap chain of the
window; `WM_PAINT` draws nothing.

| Member | What it does |
| --- | --- |
| `prepare(width, height)`, `complete()`, `set_complete()` | Device pixels; `complete()` is false after the frame was made again, so everything must be drawn. |
| `begin_draw()`, `end_draw()` | The thread's device context with the frame as its target; `end_draw()` is false if the device was lost, and the next `prepare()` makes everything again. |
| `frame()`, `width()`, `height()` | The frame bitmap and its size. |
| `scroll(dx, dy)` | Moves the frame's picture, device pixels; false means everything must be drawn. |
| `present()` | Copies the frame into the swap chain and shows it. |
| `set_margin(px)`, `set_margin_color(color)` | Extra buffer pixels for a growing window (160 by default, `YURBA_DISPLAY_SWAP_MARGIN`; before the first `present()`) and the colour shown there briefly. |
| `set_overlay(fn)` | Drawn over the frame on every `present()`; the frame is what backdrop filters read. |
| `release()` | Drops the swap chain and its buffers. |

`fit_swap_size(hwnd, need_w, need_h, w, h)` limits a swap chain's size with a margin to the window's monitor, but
never below what is needed now.

## Direct3D 12

`yurba/display/d3d12.h`, namespace `yurba::display::d3d12`.

`d3d12::device` is an [`ID3D12Device`](https://learn.microsoft.com/en-us/windows/win32/api/d3d12/nn-d3d12-id3d12device), its direct command queue and a fence on that queue, held by `std::shared_ptr`.

| Member | What it does |
| --- | --- |
| `static create(const options&)` / `create()` | Makes the device. Null if none could be made. |
| `d3d()`, `queue()`, `factory()` | The device, the direct queue the surfaces present on, the DXGI factory ([`IDXGIFactory4`](https://learn.microsoft.com/en-us/windows/win32/api/dxgi1_4/nn-dxgi1_4-idxgifactory4)). |
| `composition()` | The DirectComposition device, made on first use. |
| `adapter_luid()`, `warp()`, `removed()` | As for the Direct3D 11 device. |
| `fence()`, `signal()`, `completed()`, `wait(value, timeout)`, `idle()` | The queue's fence: `signal()` puts the next value on the queue and returns it; `wait` blocks until the GPU passes a value (`false`: timed out or the device is gone); `idle()` waits for everything queued. From one thread, or guarded. |

`d3d12::device::options` has `adapter_luid`, `choice`, `allow_warp` and `force_warp` as above, and `min_level`
([`D3D_FEATURE_LEVEL_11_0`](https://learn.microsoft.com/en-us/windows/win32/api/d3dcommon/ne-d3dcommon-d3d_feature_level)). `YURBA_D3D_DEBUG=1` turns on the debug layer where it is installed; when the installed
`d3d12SDKLayers.dll` doesn't match the Direct3D 12 runtime, the device is made without it.

`d3d12::surface` is a flip-discard swap chain on the device's queue, `B8G8R8A8_UNORM` or the format of another colour
mode, with a render target view per buffer.

| Member | What it does |
| --- | --- |
| `static create(device, hwnd, width, height, const surface_options&)` | Makes the swap chain. Null if it couldn't be made. |
| `resize(width, height)` | Waits for the queue to be done with the buffers, then resizes them. |
| `index()`, `back_buffer()`, `buffer(i)`, `buffer_count()`, `rtv()` | The buffer to draw into now (it changes with each `present`), any buffer, a render target view of the current one. |
| `present(sync_interval = 1)` | Shows the buffer; returns `present_result` like the Direct3D 11 surface. |
| `swap_chain()`, `stretched()`, `tearing()`, `frame_wait()` | The [`IDXGISwapChain3`](https://learn.microsoft.com/en-us/windows/win32/api/dxgi1_4/nn-dxgi1_4-idxgiswapchain3); as for the Direct3D 11 surface. |
| `set_color(color_mode)`, `color()`, `format()`, `set_hdr_metadata(hdr_metadata)` | As for the Direct3D 11 surface; `set_color` waits for the queue first. |

`surface_options`: `transparent`, `composition` (default `true`), `buffers` (3), `no_scaling`, `waitable_latency`,
`allow_tearing` (default `true` here), `composition_surface` and `color`, as for the Direct3D 11 surface. Drawing into a buffer and the barriers are
the program's: a buffer must be in [`D3D12_RESOURCE_STATE_PRESENT`](https://learn.microsoft.com/en-us/windows/win32/api/d3d12/ne-d3d12-d3d12_resource_states) when `present` is called.

## Vulkan

`yurba/display/vulkan.h`, namespace `yurba::display::vulkan`. `vulkan-1.dll` is loaded at run time; the header defines
`VK_NO_PROTOTYPES`, so the program loads the functions it calls through `device::instance_proc()` or `device::proc()`.

`vulkan::device` is an instance, the physical device it chose, a logical device and one queue that draws, computes and
presents, held by `std::shared_ptr`.

| Member | What it does |
| --- | --- |
| `static create(const options&)` / `create()` | Null without a Vulkan driver or a GPU that has what the options ask. |
| `instance()`, `physical()`, `handle()`, `queue()`, `queue_family()` | The Vulkan objects. |
| `instance_proc()`, `proc(name)`, `proc<F>(name)` | [`vkGetInstanceProcAddr`](https://registry.khronos.org/vulkan/specs/latest/man/html/vkGetInstanceProcAddr.html) of the loaded DLL; a device function (or an instance one); null if there is none. |
| `properties()`, `memory()`, `adapter_luid()` | The GPU's properties and memory types; its LUID as DXGI has it (0 if the driver doesn't say). |
| `enabled(extension)` | An extension from the options that the device was made with. |
| `validation()`, `validation_errors()` | The validation layer is on; the errors it reported so far. |
| `lost()`, `mark_lost()` | A call returned [`VK_ERROR_DEVICE_LOST`](https://registry.khronos.org/vulkan/specs/latest/man/html/VkResult.html): make a new device and new surfaces. The surfaces set it; a program that sees the error itself calls `mark_lost()`. |
| `idle()` | [`vkDeviceWaitIdle`](https://registry.khronos.org/vulkan/specs/latest/man/html/vkDeviceWaitIdle.html). |

`vulkan::device::options`:

| Field | Default | Meaning |
| --- | --- | --- |
| `adapter_luid`, `choice` | 0, `gpu::display` | As for the Direct3D 11 device: the Vulkan device is made on the GPU with that LUID. |
| `api_version` | [`VK_API_VERSION_1_3`](https://registry.khronos.org/vulkan/specs/latest/man/html/VK_API_VERSION_1_3.html) | The least version the GPU must have; the instance and device are made for it. |
| `required_extensions` | none | A GPU without one is passed over ([`VK_KHR_swapchain`](https://registry.khronos.org/vulkan/specs/latest/man/html/VK_KHR_swapchain.html) is always asked for). |
| `optional_extensions` | none | Enabled where the GPU has them: `enabled()` tells. |
| `instance_extensions` | none | Beyond the surface ones. |
| `features` | null | The [`VkPhysicalDeviceFeatures2`](https://registry.khronos.org/vulkan/specs/latest/man/html/VkPhysicalDeviceFeatures2.html) chain to make the device with; null: every feature of Vulkan 1.0 to 1.3 the GPU has, up to `api_version`, except [`robustBufferAccess`](https://registry.khronos.org/vulkan/specs/latest/man/html/VkPhysicalDeviceFeatures.html). |
| `application` | `"YurbaDisplay"` | The application name given to the driver. |

`YURBA_D3D_DEBUG=1` or `YURBA_VK_DEBUG=1` turns on [`VK_LAYER_KHRONOS_validation`](https://vulkan.lunarg.com/doc/sdk/latest/windows/khronos_validation_layer.html) where it is installed; its messages go
to stderr and the debugger.

`vulkan::surface` is a swap chain in a window, made again by itself when the window's size or the present mode
changes.

| Member | What it does |
| --- | --- |
| `static create(device, hwnd, width, height, const surface_options&)` | Null if the swap chain couldn't be made. |
| `resize(width, height)`, `set_vsync(vsync)` | Take effect at the next `acquire`. |
| `acquire(frame&, timeout_ns)` | The next image: `ok`; `skip` when the window is minimized or has no area; `lost`; `failed`. |
| `present()` | Shows the image acquired last. |
| `format()`, `handle()`, `image_count()`, `image(i)`, `view(i)` | The swap chain and its images. |
| `generation()` | How many times the swap chain was made: views or framebuffers of its images are made again when it changes, and pipelines if `format()` changed. |
| `set_color(color_mode)`, `color()`, `color_space()` | Another [colour mode](#colour-modes) from the next `acquire`; `false` if the surface doesn't offer it. |
| `set_hdr_metadata(hdr_metadata)` | Kept across remakes; `false` without [`VK_EXT_hdr_metadata`](https://registry.khronos.org/vulkan/specs/latest/man/html/VK_EXT_hdr_metadata.html), which the device turns on where it exists. |

A `frame` has the image's `index`, `image`, `view`, and two semaphores: wait for `acquired` before writing the image
(at the colour attachment output or transfer stage), signal `ready` with the last submit that writes it, and leave it
in [`VK_IMAGE_LAYOUT_PRESENT_SRC_KHR`](https://registry.khronos.org/vulkan/specs/latest/man/html/VkImageLayout.html). `surface_options`: `buffers` (3), `format` (for `sdr`: `B8G8R8A8_UNORM` where the surface
has it), `color` (`sdr`; `create` returns null if the surface doesn't offer it), `usage` (colour attachment and transfer destination), `vsync` (FIFO; `false`: immediate, which may tear, else mailbox).

Next: [Architecture](04-architecture.md).
