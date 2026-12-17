# Getting started

## A whole program

A frameless window with Mica, cleared to a colour every frame. The top 32 pixels are the caption: dragging them moves
the window, double-clicking maximizes it, and the edges resize it.

```cpp
#include <yurba/display/window.h>
#include <yurba/display/d3d11.h>
#include <wrl/client.h>
namespace display = yurba::display;

struct app : display::window_events
{
    std::shared_ptr<display::d3d11::device> dev;
    std::unique_ptr<display::d3d11::surface> surface;
    bool running = true;

    void draw()
    {
        if(!surface) return;
        Microsoft::WRL::ComPtr<ID3D11RenderTargetView> rtv;
        dev->d3d()->CreateRenderTargetView(surface->back_buffer(), nullptr, &rtv);
        const float clear[4] = {0, 0, 0, 0};    // transparent: Mica shows through
        dev->context()->ClearRenderTargetView(rtv.Get(), clear);
        if(surface->present() == display::present_result::lost) running = false;   // or make a new device
    }

    void on_resize(display::window&, int w, int h, float) override
    {
        if(surface) surface->resize(w, h);
        draw();
    }
    LRESULT on_hit_test(display::window& w, int, int y) override
    {
        return y < int(32 * w.scale()) ? HTCAPTION : HTCLIENT;
    }
    void on_size_move_tick(display::window&) override { draw(); }
    void on_destroy(display::window&) override { running = false; }
};

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int)
{
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    app a;
    auto win = display::window::create({.title = L"Hello", .width = 640, .height = 400, .frame = false,
                                        .background = display::backdrop::mica}, &a);
    a.dev = display::d3d11::device::create();
    if(!win || !a.dev) return 1;
    a.surface = display::d3d11::surface::create(a.dev, win->hwnd(), win->width(), win->height(),
                                         {.transparent = win->transparent()});
    a.draw();
    ShowWindow(win->hwnd(), SW_SHOWNORMAL);   // after the first frame: no white flash
    while(a.running)
    {
        MSG m;
        while(PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE))
        {
            TranslateMessage(&m);
            DispatchMessageW(&m);
        }
        if(a.running) a.draw();   // Present(1) waits for the display
    }
    return 0;
}
```

## The main pieces

- `display::window::create(options, events)` makes the window, hidden. Sizes in `window_options` are DIPs; `width()`
  and `height()` are the client area in device pixels.
- `display::d3d11::device::create()` makes a Direct3D 11 device; `device::adopt()` wraps one made elsewhere.
- `display::d3d11::surface::create(device, hwnd, width, height, options)` makes a swap chain shown in the window.
- `window_events` is how the window talks back: resizes, state changes, the hit test, the move/resize loop and every
  other message.

Next: [Building](02-building.md), then the [API](03-api.md).
