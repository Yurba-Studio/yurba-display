// The windows are never shown, so the tests take no focus and need no input.
#include <yurba/display/window.h>
#include <yurba/display/monitor.h>
#include <yurba/display/d3d11.h>
#include <d3d11.h>
#include <dcomp.h>
#include <dwmapi.h>
#include <wrl/client.h>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#pragma comment(lib, "dwmapi.lib")

using namespace yurba::display;
using namespace yurba::display::d3d11;
using Microsoft::WRL::ComPtr;

namespace
{
	int failures = 0;
	int passes = 0;

	void check(bool ok, const char* what)
	{
		if(ok)
			passes++;
		else
		{
			failures++;
			std::printf("FAIL %s\n", what);
		}
	}

	// clears the surface's back buffer and reads its top-left pixel back (BGRA)
	uint32_t clear_and_read(surface& s, const float rgba[4])
	{
		auto& dev = *s.owner();

		ID3D11Texture2D* back = s.back_buffer();
		if(!back) return 0;

		ComPtr<ID3D11RenderTargetView> rtv;
		if(FAILED(dev.d3d()->CreateRenderTargetView(back, nullptr, &rtv))) return 0;

		D3D11_TEXTURE2D_DESC d{};
		back->GetDesc(&d);
		d.Width = 1;
		d.Height = 1;
		d.Usage = D3D11_USAGE_STAGING;
		d.BindFlags = 0;
		d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
		d.MiscFlags = 0;

		ComPtr<ID3D11Texture2D> staging;
		if(FAILED(dev.d3d()->CreateTexture2D(&d, nullptr, &staging))) return 0;

		device::lock l(dev);
		dev.context()->ClearRenderTargetView(rtv.Get(), rgba);

		D3D11_BOX box{0, 0, 0, 1, 1, 1};
		dev.context()->CopySubresourceRegion(staging.Get(), 0, 0, 0, 0, back, 0, &box);

		D3D11_MAPPED_SUBRESOURCE map{};
		if(FAILED(dev.context()->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &map))) return 0;

		uint32_t px;
		std::memcpy(&px, map.pData, 4);
		dev.context()->Unmap(staging.Get(), 0);

		return px;
	}

	struct recorder : window_events
	{
			int resizes = 0;
			int last_w = 0;
			int last_h = 0;
			int states = 0;
			int minimizes = 0;
			int destroys = 0;
			int nc_destroys = 0;
			float last_scale = 0;
			int caption_below = 0; // rows above this are the caption

			void on_resize(window&, int w, int h, float s) override
			{
				resizes++;
				last_w = w;
				last_h = h;
				last_scale = s;
			}

			void on_minimize(window&) override { minimizes++; }

			void on_state(window&) override { states++; }

			LRESULT on_hit_test(window&, int, int y) override { return y < caption_below ? HTCAPTION : HTCLIENT; }

			void on_destroy(window&) override { destroys++; }

			LRESULT on_message(window&, UINT msg, WPARAM, LPARAM, bool& handled) override
			{
				if(msg == WM_NCDESTROY) nc_destroys++;

				if(msg == WM_APP + 7)
				{
					handled = true;
					return 42;
				}

				return 0;
			}
	};

	void pump()
	{
		MSG m;
		while(PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE))
		{
			TranslateMessage(&m);
			DispatchMessageW(&m);
		}
	}

	void test_device()
	{
		auto d = device::create();
		check(d != nullptr, "device::create");
		if(!d) return;

		check(d->d3d() && d->context() && d->factory(), "device parts");
		check(d->adapter_luid() != 0, "adapter luid");
		check(d->composition() != nullptr, "composition device");
		check(!d->removed(), "not removed");

		d->trim();

		// the same adapter by its LUID
		device::options o;
		o.adapter_luid = d->adapter_luid();

		auto same = device::create(o);
		check(same && same->adapter_luid() == d->adapter_luid(), "create on a given adapter");

		check(display_adapter_luid() != 0, "display_adapter_luid");
		check(d->adapter_luid() == display_adapter_luid() || d->warp(), "default: the display's GPU");

		device::options w;
		w.force_warp = true;
		auto soft = device::create(w);
		check(soft && soft->warp() && !d->warp(), "force_warp");

		device::options v;
		v.video = true;
		v.multithread_protected = true;
		v.choice = gpu_preference::low_power;
		auto video = device::create(v);
		ComPtr<ID3D11VideoDevice> vd;
		check(video && SUCCEEDED(video->d3d()->QueryInterface(IID_PPV_ARGS(&vd))), "video support");

		device::options sys;
		sys.choice = gpu_preference::system_default;
		check(device::create(sys) != nullptr, "system default adapter");

		device::options fast;
		fast.choice = gpu_preference::high_performance;
		auto big = device::create(fast);
		check(big && !big->warp(), "high-performance adapter");

		// a device made elsewhere, with enter/leave around the context
		int enters = 0;
		int leaves = 0;
		auto adopted = device::adopt(d->d3d(), [&] { enters++; }, [&] { leaves++; });
		check(adopted && adopted->d3d() == d->d3d(), "adopt keeps the device");
		{
			device::lock l(*adopted);
			check(enters == 1 && leaves == 0, "lock enters");
		}

		check(leaves == 1, "lock leaves");
		check(device::adopt(nullptr) == nullptr, "adopt(null)");
	}

	void test_window_and_surface(bool composition)
	{
		const char* kind = composition ? "composition" : "hwnd";
		recorder rec;

		window_options o;
		o.title = L"display_test";
		o.width = 320;
		o.height = 200;
		o.min_width = 100;
		o.min_height = 80;
		o.no_redirection = composition;

		auto w = window::create(o, &rec);
		check(w && w->alive(), "window::create");
		if(!w) return;

		check(!IsWindowVisible(w->hwnd()), "created hidden");
		check(w->scale() > 0, "scale");
		check(std::abs(w->width() - int(320 * w->scale() + 0.5f)) <= 1, "client width in DIPs");
		check(w->state() == "normal", "state normal");

		auto dev = device::create();

		surface_options so;
		so.composition = composition;
		auto s = surface::create(dev, w->hwnd(), w->width(), w->height(), so);
		check(s != nullptr, composition ? "surface (composition)" : "surface (hwnd)");
		if(!s) return;

		check(s->width() == w->width() && s->height() == w->height(), "surface size");

		const float red[4] = {1, 0, 0, 1};
		check(clear_and_read(*s, red) == 0xFFFF0000u, "back buffer clears");
		check(s->present(0) == present_result::ok, "present");

		// a texture copied in
		{
			D3D11_TEXTURE2D_DESC t{};
			t.Width = UINT(s->width());
			t.Height = UINT(s->height());
			t.MipLevels = 1;
			t.ArraySize = 1;
			t.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
			t.SampleDesc.Count = 1;
			t.Usage = D3D11_USAGE_DEFAULT;
			t.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;

			ComPtr<ID3D11Texture2D> src;
			dev->d3d()->CreateTexture2D(&t, nullptr, &src);
			check(src && s->present_copy(src.Get(), 0) == present_result::ok, "present_copy");
			check(s->present_copy(nullptr, 0) == present_result::failed, "present_copy(null) fails");
		}

		// resize through the window: on_resize, then the surface follows
		int before = rec.resizes;
		w->set_size(400, 300);
		pump();

		check(rec.resizes > before, "on_resize after set_size");
		check(rec.last_w == w->width() && rec.last_h == w->height(), "on_resize gets the client size");
		check(s->resize(rec.last_w, rec.last_h) && s->width() == rec.last_w, "surface resize");

		const float green[4] = {0, 1, 0, 1};
		check(clear_and_read(*s, green) == 0xFF00FF00u, "back buffer after resize");
		check(s->present(0) == present_result::ok, "present after resize");

		w->set_size(10, 10);
		pump();
		check(w->width() >= int(100 * w->scale()) - 1, "min width");

		w->set_fullscreen(true);
		pump();
		check(w->fullscreen() && w->state() == "fullscreen", "fullscreen");

		RECT wr;
		GetWindowRect(w->hwnd(), &wr);

		MONITORINFO mi{sizeof(mi)};
		GetMonitorInfoW(MonitorFromWindow(w->hwnd(), MONITOR_DEFAULTTONEAREST), &mi);

		check(EqualRect(&wr, &mi.rcMonitor) != FALSE, "fullscreen covers the monitor");

		w->set_fullscreen(false);
		pump();
		check(!w->fullscreen() && w->state() == "normal", "fullscreen off");

		// the program's hit test inside the client area
		rec.caption_below = 20;

		POINT p = {5, 5};
		ClientToScreen(w->hwnd(), &p);
		check(SendMessageW(w->hwnd(), WM_NCHITTEST, 0, MAKELPARAM(p.x, p.y)) == HTCAPTION, "hit test: caption");

		p = {5, 60};
		ClientToScreen(w->hwnd(), &p);
		check(SendMessageW(w->hwnd(), WM_NCHITTEST, 0, MAKELPARAM(p.x, p.y)) == HTCLIENT, "hit test: client");

		// other messages reach on_message
		check(SendMessageW(w->hwnd(), WM_APP + 7, 0, 0) == 42, "on_message handled");

		ShowWindow(w->hwnd(), SW_SHOWMINNOACTIVE);
		pump();
		check(rec.minimizes >= 1 && w->state() == "minimized", std::string(kind).append(": minimize").c_str());

		ShowWindow(w->hwnd(), SW_HIDE);

		s.reset();
		w->destroy();
		pump();

		check(!w->alive() && rec.destroys == 1 && rec.nc_destroys == 1, "destroy");

		w.reset();
	}

	void test_frameless()
	{
		recorder rec;

		window_options o;
		o.frame = false;
		o.background = backdrop::transparent;
		o.width = 300;
		o.height = 200;

		auto w = window::create(o, &rec);
		check(w && w->transparent(), "frameless transparent window");
		if(!w) return;

		RECT wr;
		RECT cr;
		GetWindowRect(w->hwnd(), &wr);
		GetClientRect(w->hwnd(), &cr);

		POINT client = {0, 0};
		ClientToScreen(w->hwnd(), &client);

		const float s96 = w->scale();
		const int right = client.x + cr.right;
		const int bottom = client.y + cr.bottom;
		const int middle_x = client.x + cr.right / 2;
		const int middle_y = client.y + cr.bottom / 2;

		check(cr.right == std::lround(300 * s96) && cr.bottom == std::lround(200 * s96), "frameless: client size");
		check(client.y == wr.top && client.x > wr.left && right < wr.right && bottom < wr.bottom,
		      "frameless: resize edges outside the client area, the top one inside");

		const auto hit = [&](int x, int y)
		{
			return SendMessageW(w->hwnd(), WM_NCHITTEST, 0, MAKELPARAM(x, y));
		};
		check(hit(client.x, middle_y) == HTCLIENT && hit(right - 1, middle_y) == HTCLIENT && hit(middle_x, bottom - 1) == HTCLIENT,
		      "frameless: the client area up to its edges");
		check(hit(client.x - 1, middle_y) == HTLEFT && hit(right, middle_y) == HTRIGHT && hit(middle_x, bottom) == HTBOTTOM &&
		          hit(middle_x, client.y) == HTTOP,
		      "frameless: resize edges");
		check(hit(client.x - 1, client.y) == HTTOPLEFT && hit(right, client.y) == HTTOPRIGHT && hit(client.x, bottom) == HTBOTTOMLEFT &&
		          hit(right - 1, bottom) == HTBOTTOMRIGHT && hit(right, bottom - 1) == HTBOTTOMRIGHT,
		      "frameless: resize corners");

		check(SendMessageW(w->hwnd(), WM_GETOBJECT, 0, OBJID_TITLEBAR) < 0, "frameless: no title bar for screen readers");

		const auto client_size = [](window& of)
		{
			RECT r;
			GetClientRect(of.hwnd(), &r);
			return SIZE{r.right, r.bottom};
		};

		w->set_fullscreen(true);
		RECT full;
		GetWindowRect(w->hwnd(), &full);
		SIZE size = client_size(*w);
		check(size.cx == full.right - full.left && size.cy == full.bottom - full.top, "frameless: full screen is all client area");
		w->set_fullscreen(false);
		size = client_size(*w);
		check(size.cx == cr.right && size.cy == cr.bottom, "frameless: back from full screen");

		// maximized by its style only, which shows nothing
		const LONG style = GetWindowLongW(w->hwnd(), GWL_STYLE);
		SetWindowLongW(w->hwnd(), GWL_STYLE, style | WS_MAXIMIZE);
		NCCALCSIZE_PARAMS calc{};
		calc.rgrc[0] = {-8, -8, 808, 608};
		SendMessageW(w->hwnd(), WM_NCCALCSIZE, TRUE, (LPARAM) &calc);
		const RECT& inset = calc.rgrc[0];
		const int edge = client.x - wr.left;
		check(inset.left == -8 + edge && inset.right == 808 - edge && inset.top == -8 + edge && inset.bottom == 608 - edge &&
		          hit(right - 1, middle_y) == HTCLIENT && hit(middle_x, client.y) == HTCLIENT,
		      "frameless: a maximized window stays on the monitor and has no edges");
		SetWindowLongW(w->hwnd(), GWL_STYLE, style);

		MINMAXINFO limits{};
		w->set_min_size(100, 50);
		SendMessageW(w->hwnd(), WM_GETMINMAXINFO, 0, (LPARAM) &limits);
		check(limits.ptMinTrackSize.x == std::lround(100 * s96) + (wr.right - wr.left - cr.right) &&
		          limits.ptMinTrackSize.y == std::lround(50 * s96) + (wr.bottom - wr.top - cr.bottom),
		      "frameless: the smallest client area");

		window_options fixed = o;
		fixed.resizable = false;
		fixed.x = 40;
		fixed.y = 30;
		auto still = window::create(fixed, &rec);
		fixed.resizable = true;
		auto placed = window::create(fixed, &rec);
		if(still && placed)
		{
			RECT r;
			GetWindowRect(still->hwnd(), &r);
			check(client_size(*still).cx == r.right - r.left && r.left == 40, "frameless, not resizable: no edges");

			POINT at = {0, 0};
			ClientToScreen(placed->hwnd(), &at);
			check(at.x == 40 && at.y == 30, "frameless: placed by its visible corner");
		}

		auto dev = device::create();

		surface_options so;
		so.transparent = true;
		auto s = surface::create(dev, w->hwnd(), w->width(), w->height(), so);
		check(s != nullptr, "transparent surface");
		if(s)
		{
			const float half[4] = {0, 0, 0.5f, 0.5f};
			uint32_t px = clear_and_read(*s, half);
			check((px >> 24) == 0x80 || (px >> 24) == 0x7F, "premultiplied alpha kept");
			check(s->present(0) == present_result::ok, "transparent present");
		}

		// a framed window with a transparent backdrop gets none
		window_options f;
		f.background = backdrop::transparent;
		auto framed = window::create(f, nullptr);
		check(framed && !framed->transparent() && framed->options().background == backdrop::none, "framed: no transparent");
	}

	// popups (menus, bubbles), the aspect ratio, corners, message windows
	void test_popup_and_more()
	{
		recorder rec;

		window_options owner_o;
		owner_o.width = 200;
		owner_o.height = 150;

		auto owner = window::create(owner_o, &rec);
		check(owner != nullptr, "popup owner");
		if(!owner) return;

		recorder prec;

		window_options o;
		o.popup = true;
		o.owner = owner->hwnd();
		o.activate = false;
		o.layered = true;
		o.x = 100;
		o.y = 120;
		o.width = 64;
		o.height = 32;
		o.class_name = L"YurbaDisplayTestPopup";
		o.double_clicks = true;
		o.arrow_cursor = true;

		auto pop = window::create(o, &prec);
		check(pop != nullptr, "popup");
		if(!pop) return;

		HWND h = pop->hwnd();
		DWORD st = (DWORD) GetWindowLongW(h, GWL_STYLE);
		DWORD ex = (DWORD) GetWindowLongW(h, GWL_EXSTYLE);

		check((st & WS_POPUP) && !(st & (WS_CAPTION | WS_THICKFRAME)), "popup: WS_POPUP without a frame");
		check((ex & WS_EX_NOACTIVATE) && (ex & WS_EX_LAYERED) && !(ex & WS_EX_TRANSPARENT), "popup: no-activate, layered");
		check(GetWindow(h, GW_OWNER) == owner->hwnd(), "popup: owner");

		RECT wr;
		GetWindowRect(h, &wr);
		check(wr.left == 100 && wr.top == 120 && wr.right - wr.left == 64 && wr.bottom - wr.top == 32, "popup: placed in pixels as given");

		WNDCLASSEXW wc{sizeof(wc)};
		GetClassInfoExW(GetModuleHandleW(nullptr), L"YurbaDisplayTestPopup", &wc);
		check((wc.style & CS_DBLCLKS) && wc.hCursor, "popup: class with double clicks and the arrow");

		check(SendMessageW(h, WM_MOUSEACTIVATE, (WPARAM) owner->hwnd(), MAKELPARAM(HTCLIENT, WM_LBUTTONDOWN)) == MA_NOACTIVATE,
		      "popup: not activated by a click");
		check(SendMessageW(h, WM_NCHITTEST, 0, MAKELPARAM(110, 130)) == HTCLIENT, "popup: client hit");

		// a layered picture: 64 x 32 premultiplied, half transparent
		HDC screen = GetDC(nullptr);
		HDC dc = CreateCompatibleDC(screen);

		BITMAPINFO bi{};
		bi.bmiHeader = {sizeof(BITMAPINFOHEADER), 64, -32, 1, 32, BI_RGB};
		void* bits = nullptr;
		HBITMAP bmp = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);

		for(int i = 0; i < 64 * 32; i++)
			((uint32_t*) bits)[i] = 0x80400000;

		HGDIOBJ old = SelectObject(dc, bmp);
		check(pop->present_layered(dc, {140, 160}, {64, 32}, 200), "present_layered");

		GetWindowRect(h, &wr);
		check(wr.left == 140 && wr.top == 160, "present_layered moves the window");

		SelectObject(dc, old);
		DeleteObject(bmp);
		DeleteDC(dc);
		ReleaseDC(nullptr, screen);

		// click-through, cloaked
		window_options t = o;
		t.layered = false;
		t.click_through = true;
		t.cloaked = true;

		auto through = window::create(t, &prec);
		check(through && (GetWindowLongW(through->hwnd(), GWL_EXSTYLE) & WS_EX_TRANSPARENT), "click_through style");
		check(through && SendMessageW(through->hwnd(), WM_NCHITTEST, 0, MAKELPARAM(110, 130)) == HTTRANSPARENT, "click_through hit");

		BOOL cloaked = FALSE;
		if(through) DwmGetWindowAttribute(through->hwnd(), DWMWA_CLOAKED, &cloaked, sizeof(cloaked));
		check(cloaked != FALSE, "cloaked");
		check(through && through->hwnd() && SendMessageW(through->hwnd(), WM_APP + 7, 0, 0) == 42, "popup messages reach on_message");

		through.reset();
		pop.reset();
		check(prec.destroys == 2, "popups destroyed");

		// the aspect ratio while resizing; no maximize box
		window_options a;
		a.frame = false;
		a.width = 320;
		a.height = 180;
		a.aspect_ratio = 16.0 / 9;
		a.maximizable = false;
		a.corner = corners::round;

		auto aw = window::create(a, &rec);
		check(aw != nullptr, "aspect window");
		if(aw)
		{
			check(!(GetWindowLongW(aw->hwnd(), GWL_STYLE) & WS_MAXIMIZEBOX), "maximizable false: no maximize box");

			RECT outer;
			RECT inner;
			GetWindowRect(aw->hwnd(), &outer);
			GetClientRect(aw->hwnd(), &inner);
			const int ax = outer.right - outer.left - inner.right;
			const int ay = outer.bottom - outer.top - inner.bottom;

			RECT r = {0, 0, 400 + ax, 100};
			SendMessageW(aw->hwnd(), WM_SIZING, WMSZ_RIGHT, (LPARAM) &r);
			check(r.right == 400 + ax && r.bottom == 225 + ay, "aspect: width drives height");

			r = {0, 0, 100 + ax, 90 + ay};
			SendMessageW(aw->hwnd(), WM_SIZING, WMSZ_TOPLEFT, (LPARAM) &r);
			check(r.right == 100 + ax && r.bottom == 90 + ay && r.left == 0 && r.top == 90 - 56, "aspect: the corner keeps the far edges");

			r = {0, 0, 100 + ax, 90 + ay};
			SendMessageW(aw->hwnd(), WM_SIZING, WMSZ_BOTTOM, (LPARAM) &r);
			check(r.right == 160 + ax && r.bottom == 90 + ay, "aspect: height drives width");

			aw->set_aspect_ratio(0);
			r = {0, 0, 100, 90};
			SendMessageW(aw->hwnd(), WM_SIZING, WMSZ_RIGHT, (LPARAM) &r);
			check(r.right == 100 && r.bottom == 90, "aspect 0: free");
		}

		// a framed window keeps the ratio of its client area
		window_options f;
		f.width = 320;
		f.height = 160;
		f.aspect_ratio = 2;

		auto fw = window::create(f, &rec);
		if(fw)
		{
			RECT wr2;
			RECT cr2;
			GetWindowRect(fw->hwnd(), &wr2);
			GetClientRect(fw->hwnd(), &cr2);

			const int fx = (wr2.right - wr2.left) - cr2.right;
			const int fy = (wr2.bottom - wr2.top) - cr2.bottom;

			RECT r = {0, 0, 400 + fx, 10};
			SendMessageW(fw->hwnd(), WM_SIZING, WMSZ_RIGHT, (LPARAM) &r);
			check(r.bottom - fy == 200, "aspect: of the client area of a framed window");
		}

		int got = 0;
		auto mw = message_window::create(
			[&](UINT msg, WPARAM wp, LPARAM, bool& handled) -> LRESULT
			{
				if(msg != WM_APP + 3) return 0;
				got += (int) wp;
				handled = true;
				return 7;
			},
			L"YurbaDisplayTestMessages");

		check(mw && mw->hwnd(), "message_window");
		if(mw)
		{
			check(SendMessageW(mw->hwnd(), WM_APP + 3, 5, 0) == 7 && got == 5, "message_window: handler answers");

			PostMessageW(mw->hwnd(), WM_APP + 3, 2, 0);
			pump();
			check(got == 7, "message_window: posted message");
			check(SendMessageW(mw->hwnd(), WM_APP + 4, 0, 0) == 0, "message_window: default processing");

			mw->set_handler({});
			check(SendMessageW(mw->hwnd(), WM_APP + 3, 5, 0) == 0 && got == 7, "message_window: set_handler");

			HWND mh = mw->hwnd();
			mw.reset();
			check(!IsWindow(mh), "message_window: destroyed with the object");
		}

		auto second = message_window::create(nullptr, L"YurbaDisplayTestMessages");
		check(second != nullptr, "message_window: the class is reused");
	}

	void test_caption_less()
	{
		recorder rec;

		window_options o;
		o.caption = false;
		o.width = 300;
		o.height = 200;
		o.no_redirection = false;
		o.background_color = 0x123456;

		auto w = window::create(o, &rec);
		check(w != nullptr, "caption-less window");
		if(!w) return;

		HWND h = w->hwnd();
		RECT wr;
		RECT cr;
		GetWindowRect(h, &wr);
		GetClientRect(h, &cr);

		POINT origin = {0, 0};
		ClientToScreen(h, &origin);

		check(origin.y == wr.top && origin.x > wr.left, "caption-less: no title bar, side frame kept");
		check(cr.right == LONG(std::lround(300 * w->scale())) && cr.bottom == LONG(std::lround(200 * w->scale())),
		      "caption-less: client size");

		auto hit = [&](int x, int y)
		{
			POINT p = {x, y};
			ClientToScreen(h, &p);
			return SendMessageW(h, WM_NCHITTEST, 0, MAKELPARAM(p.x, p.y));
		};

		rec.caption_below = 30;
		check(hit(cr.right / 2, 1) == HTTOP, "caption-less: top edge resizes");
		check(hit(1, 1) == HTTOPLEFT && hit(cr.right - 2, 1) == HTTOPRIGHT, "caption-less: top corners");
		check(hit(cr.right / 2, 20) == HTCAPTION && hit(cr.right / 2, 100) == HTCLIENT, "caption-less: program's caption");
		check(SendMessageW(h, WM_NCHITTEST, 0, MAKELPARAM((wr.left + wr.right) / 2, wr.bottom - 1)) == HTBOTTOM,
		      "caption-less: bottom frame");

		// the background color, painted by WM_ERASEBKGND
		HDC dc = CreateCompatibleDC(nullptr);
		HDC screen = GetDC(nullptr);
		HBITMAP bmp = CreateCompatibleBitmap(screen, 4, 4);
		ReleaseDC(nullptr, screen);
		HGDIOBJ old = SelectObject(dc, bmp);

		SendMessageW(h, WM_ERASEBKGND, (WPARAM) dc, 0);
		check(GetPixel(dc, 1, 1) == RGB(0x12, 0x34, 0x56), "background color");

		w->set_background_color(0x00FF00);
		SendMessageW(h, WM_ERASEBKGND, (WPARAM) dc, 0);
		check(GetPixel(dc, 1, 1) == RGB(0, 0xFF, 0), "set_background_color");

		SelectObject(dc, old);
		DeleteObject(bmp);
		DeleteDC(dc);

		// full screen and back keeps the caption-less frame
		w->set_fullscreen(true);
		pump();

		RECT fr;
		GetClientRect(h, &fr);

		MONITORINFO mi{sizeof(mi)};
		GetMonitorInfoW(MonitorFromWindow(h, MONITOR_DEFAULTTONEAREST), &mi);

		check(fr.right == mi.rcMonitor.right - mi.rcMonitor.left && fr.bottom == mi.rcMonitor.bottom - mi.rcMonitor.top,
		      "caption-less fullscreen: client = monitor");
		check(hit(fr.right / 2, 1) == HTCLIENT, "caption-less fullscreen: no resize edge");

		w->set_fullscreen(false);
		pump();

		RECT back;
		GetWindowRect(h, &back);
		check(EqualRect(&back, &wr) != FALSE, "caption-less fullscreen off: same rectangle");

		// release: the HWND stays without the object and gets no more events
		HWND kept = w->release();
		check(kept == h && !w->alive() && w->release() == nullptr, "release");

		w.reset();
		check(IsWindow(kept) && rec.destroys == 0, "released window outlives the object");
		check(SendMessageW(kept, WM_APP + 7, 0, 0) == 0, "released window: default processing");

		DestroyWindow(kept);
		check(rec.destroys == 0 && rec.nc_destroys == 0, "released window: no events");

		// both sizes 0: Windows picks the size and place
		window_options d;
		d.width = 0;
		d.height = 0;

		auto dw = window::create(d, nullptr);

		RECT dr{};
		if(dw) GetWindowRect(dw->hwnd(), &dr);

		check(dw && dr.right - dr.left > 100 && dr.bottom - dr.top > 100, "default size");
	}

	void test_surface_options()
	{
		window_options o;
		o.no_redirection = false;

		auto w = window::create(o, nullptr);

		auto dev = device::create();
		if(!w || !dev) return check(false, "surface options: window and device");

		surface_options so;
		so.composition = false;
		so.discard = true;
		so.no_scaling = true;
		so.waitable_latency = 1;

		// larger than the window: buffers with a margin
		auto s = surface::create(dev, w->hwnd(), w->width() + 64, w->height() + 64, so);
		check(s != nullptr, "discard + no scaling + waitable");
		if(!s) return;

		check(s->frame_wait() != nullptr, "frame_wait");
		check(WaitForSingleObject(s->frame_wait(), 1000) == WAIT_OBJECT_0, "frame_wait signalled");

		DXGI_SWAP_CHAIN_DESC1 d{};
		s->swap_chain()->GetDesc1(&d);
		check(d.SwapEffect == DXGI_SWAP_EFFECT_FLIP_DISCARD && (d.Flags & DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT), "desc");
		check(d.Scaling == (s->stretched() ? DXGI_SCALING_STRETCH : DXGI_SCALING_NONE), "scaling none or stretched");

		check(s->resize(w->width() + 128, w->height() + 128), "waitable resize");

		const float blue[4] = {0, 0, 1, 1};
		check(clear_and_read(*s, blue) == 0xFF0000FFu, "waitable back buffer");
		check(s->present(0) == present_result::ok, "waitable present");

		// a composition surface handle, as a process without the window gets it
		HANDLE handle = nullptr;
		if(FAILED(DCompositionCreateSurfaceHandle(COMPOSITIONOBJECT_ALL_ACCESS, nullptr, &handle)))
			return check(false, "DCompositionCreateSurfaceHandle");

		surface_options ho;
		ho.composition_surface = handle;
		ho.discard = true;
		auto hs = surface::create(dev, nullptr, 200, 100, ho);
		check(hs != nullptr, "surface on a composition handle");

		if(hs)
		{
			check(clear_and_read(*hs, blue) == 0xFF0000FFu, "handle back buffer");
			check(hs->present(0) == present_result::ok, "handle present");
			check(hs->resize(300, 120) && hs->width() == 300, "handle resize");
		}

		hs.reset();
		CloseHandle(handle);
		check(surface::create(dev, nullptr, 10, 10, surface_options()) == nullptr, "no window, no handle");
	}

	void test_misc()
	{
		HICON icon = app_icon(32);
		check(icon != nullptr, "app_icon");

		system_dark();

		window_options o;
		o.class_name = L"YurbaDisplayTestClass";

		auto w = window::create(o, nullptr);

		wchar_t name[64]{};
		check(w && GetClassNameW(w->hwnd(), name, 64) && !wcscmp(name, L"YurbaDisplayTestClass"), "own window class");
		if(w)
		{
			w->set_title(L"t2");

			wchar_t t[8]{};
			GetWindowTextW(w->hwnd(), t, 8);
			check(!wcscmp(t, L"t2"), "set_title");

			w->set_theme(title_theme::dark);
			check(w->options().theme == title_theme::dark, "set_theme");
		}
	}

	struct monitor_counter : window_events
	{
			int changes = 0;

			void on_monitor(window&) override { changes++; }
	};

	void test_monitors()
	{
		const auto all = monitors();
		check(!all.empty() && all[0].primary, "monitors: the primary first");

		bool ok = true;
		for(const auto& m : all)
		{
			ok = ok && m.handle && !m.device.empty() && m.bounds.right > m.bounds.left && m.work.bottom > m.work.top;
			ok = ok && m.refresh_rate > 1 && m.scale >= 1 && m.bits_per_color >= 6 && m.adapter_luid != 0;
			ok = ok && (!m.hdr_on || m.hdr_supported);

			std::printf("monitor %ls \"%ls\": %.2f Hz, %d bits, HDR %s, %.0f nits peak, SDR white %.0f\n", m.device.c_str(), m.name.c_str(),
			            m.refresh_rate, m.bits_per_color,
			            m.hdr_on          ? "on"
			            : m.hdr_supported ? "off"
			                              : "no",
			            m.max_luminance, m.sdr_white);
		}

		check(ok, "monitors: areas, refresh rates, GPUs");

		const monitor_info p = monitor_of(HMONITOR(nullptr));
		check(p.primary && p.handle == all[0].handle && p.refresh_rate == all[0].refresh_rate, "monitor_of(null) is the primary");

		std::printf("tearing %s\n", tearing_supported() ? "supported" : "not supported");

		monitor_counter mc;

		window_options o;
		o.animations = false;

		auto w = window::create(o, &mc);
		if(!w) return check(false, "monitors: window");

		check(monitor_of(w->hwnd()).handle == w->monitor(), "monitor_of(window)");

		SendMessageW(w->hwnd(), WM_DISPLAYCHANGE, 32, 0);
		check(mc.changes == 1, "on_monitor after a display change");
	}

	struct child_events : window_events
	{
			int sizes = 0;
			int resizes = 0;
			int destroys = 0;
			std::unique_ptr<window>* owner = nullptr; // deleted inside its own WM_DESTROY

			void on_resize(window&, int, int, float) override { resizes++; }

			void on_destroy(window&) override { destroys++; }

			LRESULT on_message(window&, UINT msg, WPARAM, LPARAM, bool& handled) override
			{
				if(msg == WM_SIZE) sizes++;

				if(msg == WM_DESTROY && owner)
				{
					owner->reset();
					handled = true;
				}

				if(msg == WM_NCHITTEST)
				{
					handled = true;
					return HTBORDER;
				}

				return 0;
			}
	};

	void test_child_windows()
	{
		window_options po;
		po.width = 400;
		po.height = 300;

		auto parent = window::create(po, nullptr);
		if(!parent) return check(false, "child: parent");

		child_events ce;

		window_options co;
		co.parent = parent->hwnd();
		co.x = 10;
		co.y = 20;
		co.width = 100;
		co.height = 50;
		co.class_name = L"YurbaDisplayChild";

		auto c = window::create(co, &ce);
		if(!c) return check(false, "child window");

		HWND h = c->hwnd();
		check(GetParent(h) == parent->hwnd() && (GetWindowLongW(h, GWL_STYLE) & WS_CHILD), "child: parent and style");

		RECT r;
		GetWindowRect(h, &r);
		MapWindowPoints(nullptr, parent->hwnd(), (POINT*) &r, 2);
		check(r.left == 10 && r.top == 20 && c->width() == 100 && c->height() == 50, "child: place and size in pixels");

		const int sizes = ce.sizes;
		const int resizes = ce.resizes;

		SetWindowPos(h, nullptr, 0, 0, 120, 60, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
		check(ce.sizes == sizes + 1 && ce.resizes == resizes + 1 && c->width() == 120,
		      "child: on_message sees WM_SIZE first, then on_resize");
		check(SendMessageW(h, WM_NCHITTEST, 0, 0) == HTBORDER, "child: on_message answers first");

		child_events gone;
		co.class_name = L"YurbaDisplayChild";
		std::unique_ptr<window> d = window::create(co, &gone);
		gone.owner = &d;

		HWND dh = d ? d->hwnd() : nullptr;
		DestroyWindow(dh);
		check(!d && !IsWindow(dh), "child: deleted inside its own WM_DESTROY");

		parent->destroy();
		check(!c->alive() && ce.destroys == 1, "child: destroyed with the parent");
		c.reset();
	}

	// deletes its window as soon as it gets another size
	struct closing_events : window_events
	{
			std::unique_ptr<window>* owner = nullptr;

			void on_resize(window&, int, int, float) override
			{
				if(owner) owner->reset();
			}
	};

	void test_deleted_on_resize()
	{
		window_options o;
		o.width = 300;
		o.height = 200;

		{
			closing_events e;
			std::unique_ptr<window> w = window::create(o, &e);
			if(!w) return check(false, "deleted on resize: window");

			e.owner = &w;

			HWND h = w->hwnd();
			RECT r;
			GetWindowRect(h, &r);
			r.right += 150;
			r.bottom += 100;

			SendMessageW(h, WM_DPICHANGED, MAKEWPARAM(144, 144), reinterpret_cast<LPARAM>(&r));

			check(!w && !IsWindow(h), "deleted inside a change of DPI");
		}

		closing_events e;
		std::unique_ptr<window> w = window::create(o, &e);
		if(!w) return check(false, "deleted on resize: window");

		e.owner = &w;
		HWND h = w->hwnd();
		w->set_fullscreen(true);
		check(!w && !IsWindow(h), "deleted on the way to full screen");
	}

	bool raw_mouse_to(HWND h)
	{
		UINT n = 0;
		GetRegisteredRawInputDevices(nullptr, &n, sizeof(RAWINPUTDEVICE));

		std::vector<RAWINPUTDEVICE> d(n);
		if(n) GetRegisteredRawInputDevices(d.data(), &n, sizeof(RAWINPUTDEVICE));

		for(const auto& x : d)
			if(x.usUsagePage == 1 && x.usUsage == 2 && x.hwndTarget == h) return true;

		return false;
	}

	// The test windows are never active, so the cursor itself is never held or moved.
	void test_cursor_modes()
	{
		auto w = window::create(window_options(), nullptr);
		if(!w) return check(false, "cursor: window");

		check(w->cursor() == cursor_mode::normal && !raw_mouse_to(w->hwnd()), "cursor: normal at first");

		w->set_cursor_mode(cursor_mode::locked);
		check(w->cursor() == cursor_mode::locked && raw_mouse_to(w->hwnd()), "cursor: locked takes raw mouse input");

		w->set_cursor_mode(cursor_mode::confined);
		check(w->cursor() == cursor_mode::confined && !raw_mouse_to(w->hwnd()), "cursor: confined, no raw input");

		LRESULT set = SendMessageW(w->hwnd(), WM_SETCURSOR, (WPARAM) w->hwnd(), MAKELPARAM(HTCLIENT, WM_MOUSEMOVE));
		check(set == FALSE, "cursor: confined leaves WM_SETCURSOR to the program");

		w->set_cursor_mode(cursor_mode::hidden);
		set = SendMessageW(w->hwnd(), WM_SETCURSOR, (WPARAM) w->hwnd(), MAKELPARAM(HTCLIENT, WM_MOUSEMOVE));
		check(set == TRUE, "cursor: hidden answers WM_SETCURSOR");

		w->set_cursor_mode(cursor_mode::locked);
		HWND h = w->hwnd();
		w.reset();
		check(!raw_mouse_to(h), "cursor: raw input ends with the window");
	}

	void test_color_modes(bool composition)
	{
		auto dev = device::create();
		auto w = window::create(window_options(), nullptr);

		if(!dev || !w) return check(false, "color: device and window");

		surface_options so;
		so.composition = composition;
		so.color = color_mode::scrgb;

		auto s = surface::create(dev, w->hwnd(), w->width(), w->height(), so);

		check(s && s->color() == color_mode::scrgb && s->format() == DXGI_FORMAT_R16G16B16A16_FLOAT, "d3d11: scRGB surface");
		if(!s) return;

		D3D11_TEXTURE2D_DESC d{};
		s->back_buffer()->GetDesc(&d);
		check(d.Format == DXGI_FORMAT_R16G16B16A16_FLOAT && s->present(1) == present_result::ok, "d3d11: scRGB buffers and present");

		check(s->set_hdr_metadata(hdr_metadata()), "d3d11: HDR metadata");

		check(s->set_color(color_mode::sdr10) && s->format() == DXGI_FORMAT_R10G10B10A2_UNORM, "d3d11: 10-bit SDR");
		s->back_buffer()->GetDesc(&d);
		check(d.Format == DXGI_FORMAT_R10G10B10A2_UNORM && s->present(1) == present_result::ok, "d3d11: 10-bit buffers and present");

		// Windows maps HDR10 to SDR on a monitor without HDR
		check(s->set_color(color_mode::hdr10) && s->format() == DXGI_FORMAT_R10G10B10A2_UNORM && s->present(1) == present_result::ok,
		      "d3d11: HDR10");

		check(s->set_color(color_mode::sdr) && s->format() == DXGI_FORMAT_B8G8R8A8_UNORM, "d3d11: back to SDR");

		const float green[4] = {0, 1, 0, 1};
		check(clear_and_read(*s, green) == 0xFF00FF00 && s->present(1) == present_result::ok, "d3d11: SDR draws again");
	}
} // namespace

void gpu_check(bool ok, const char* what)
{
	check(ok, what);
}

void gpu_pump()
{
	pump();
}

void test_gpu_backends();
void test_d2d();
void test_image();
void test_rhi();
void test_draw();
void test_host();

int main()
{
	SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

	test_device();
	test_window_and_surface(true);
	test_window_and_surface(false);
	test_frameless();
	test_caption_less();
	test_popup_and_more();
	test_surface_options();
	test_misc();
	test_monitors();
	test_child_windows();
	test_deleted_on_resize();
	test_cursor_modes();
	test_color_modes(true);
	test_color_modes(false);
	test_gpu_backends();
	test_d2d();
	test_image();
	test_rhi();
	test_draw();
	test_host();

	std::printf("%d passed, %d failed\n", passes, failures);
	return failures ? 1 : 0;
}
