# Testing

Build the `x64-release` preset (see [Building](02-building.md)), then run:

```
dist\x64-release\display_test.exe
```

It checks:

- making a device, on the display's GPU by default and on a given one by LUID; `display_adapter_luid`; `force_warp`;
  video support and multithread protection on the low-power GPU; the system default adapter; the high-performance
  GPU; the composition device; `trim`;
- adopting a device: the same `ID3D11Device`, `enter` and `leave` around `device::lock`;
- a window and a surface, both as a composition swap chain and as a window swap chain: the size in DIPs, clearing
  the back buffer and reading the pixel back, `present`, `present_copy`, resizing through the window (`on_resize`)
  and then the surface, the minimum size, full screen over the whole monitor and back, the program's hit test for
  the caption, messages passed to `on_message`, minimizing, and `on_destroy` and `WM_NCDESTROY` on destroy;
- a frameless transparent window: client area = window, the resize corner, premultiplied alpha kept in the back
  buffer; a framed window asking for a transparent backdrop gets none;
- a window without a title bar (`caption = false`): no title bar, the side frame kept, the client size, the top edge and
  its corners resizing, the program's caption, the bottom frame; `background_color` and `set_background_color`
  painting `WM_ERASEBKGND`; full screen and back to the same rectangle; `release` (the HWND stays, gets the default
  processing and calls no events); a window whose size and place Windows picks;
- a popup: `WS_POPUP` without a frame, no-activate and layered styles, the owner, placed in pixels as given, the
  class with double clicks and the arrow, `WM_MOUSEACTIVATE`, `present_layered` placing it; a click-through,
  cloaked popup; `on_message` and `on_destroy` for popups;
- the aspect ratio while resizing from a side, a corner and the bottom, of a frameless and of a framed window's client
  area, and turned off; no maximize box;
- a message window: its handler's answer, a posted message, the default processing, `set_handler`, destroyed with the
  object, its class reused;
- a window swap chain with `discard`, `no_scaling` and `waitable_latency`: its description, `frame_wait` signalled,
  buffers larger than the window, resizing, drawing and presenting;
- a swap chain on a DirectComposition surface handle with no window: drawing, presenting, resizing; no window and no
  handle gives null;
- the window class name, `set_title`, `set_theme`, `app_icon`;
- monitors: the primary first, areas, refresh rates and GPUs, HDR only where supported, `monitor_of` for the primary
  and for a window, `on_monitor` after `WM_DISPLAYCHANGE`;
- a child window: its parent and style, placed and sized in pixels, `on_message` before `on_resize`, `on_message`
  answering first, deleted inside its own `WM_DESTROY`, destroyed with its parent;
- cursor modes: raw mouse input registered only while `locked` and gone with the window, `WM_SETCURSOR` answered only
  in `hidden` and `locked`;
- colour modes of both kinds of Direct3D 11 swap chain: scRGB, 10-bit SDR and HDR10 buffers and presents, HDR
  metadata, back to SDR and drawing;
- Direct2D: the factories and the shared device, a context per thread and their generations, a lost device bumping
  the generation once and making a new device, GPU memory, `paint_pixels`; a `frame_slot` uploading pixels into one
  texture until the size changes, `frame_bitmap` keeping its view, none for another generation, `draw_frame`
  reporting the device pixels drawn; a `window_surface`: drawing, reading the frame back, an overlay on `present`,
  scrolling, growing with the old picture kept, presenting after a lost device; `fit_swap_size`;
- Direct3D 12: the device on the display's GPU, by LUID and on WARP, the fence's `signal` and `wait`, the composition
  device; a window swap chain: its size and buffers, clearing a buffer and reading it back, `present` moving to the
  next buffer, resizing, presenting without vsync, scRGB, 10-bit SDR, HDR metadata and back to SDR; no window and no
  handle gives null;
- Vulkan (skipped without a Vulkan driver): the device on the display's GPU, by LUID and on the high-performance GPU,
  version 1.3, `enabled()`, `proc()`, a required extension no GPU has, optional extensions; a surface: its size,
  `B8G8R8A8` images, clearing an image and reading it back, `present`, resizing, without vsync, the same mode making
  nothing again, a minimized window's `acquire`, the scRGB and 10-bit modes where the surface offers them (a green
  pixel read back in each format), back to SDR, HDR metadata exactly when the extension is on, and no validation
  errors when the layer is installed.

The windows are never shown or activated (the minimize check uses `SW_SHOWMINNOACTIVE`), so the test takes no focus,
needs no input, and never holds or moves the cursor. It prints `FAIL <check>` for each failed check and `N passed, M failed`, and exits with 0 when all
passed.
