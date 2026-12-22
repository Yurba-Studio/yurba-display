// Called from display_test.cpp.
#include <yurba/display/window.h>
#include "../src/draw/d2d/shared.h"
#include <yurba/display/video.h>
#include "../src/draw/d2d/native.h"
#include <thread>

using namespace yurba::display;
using d2d::ComPtr;

// display_test.cpp's
void gpu_check(bool ok, const char* what);
#define check gpu_check

namespace
{
	// pixel (x, y) of a frame bitmap, BGRA
	uint32_t read_pixel(ID2D1DeviceContext5* dc, ID2D1Bitmap1* frame, UINT x, UINT y)
	{
		ComPtr<ID2D1Bitmap1> cpu;
		D2D1_BITMAP_PROPERTIES1 p =
			D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_CPU_READ | D2D1_BITMAP_OPTIONS_CANNOT_DRAW, frame->GetPixelFormat());

		if(FAILED(dc->CreateBitmap(D2D1::SizeU(1, 1), nullptr, 0, p, &cpu))) return 0;

		D2D1_POINT_2U at = D2D1::Point2U(0, 0);
		D2D1_RECT_U src = D2D1::RectU(x, y, x + 1, y + 1);

		if(FAILED(cpu->CopyFromBitmap(&at, frame, &src))) return 0;

		D2D1_MAPPED_RECT m{};
		if(FAILED(cpu->Map(D2D1_MAP_OPTIONS_READ, &m))) return 0;

		uint32_t px = *reinterpret_cast<const uint32_t*>(m.bits) | 0xFF000000u;
		cpu->Unmap();

		return px;
	}

	void fill(ID2D1DeviceContext5* dc, D2D1_RECT_F r, D2D1_COLOR_F c)
	{
		ComPtr<ID2D1SolidColorBrush> b;
		dc->CreateSolidColorBrush(c, &b);
		if(b) dc->FillRectangle(r, b.Get());
	}

	void test_shared()
	{
		d2d::shared& g = d2d::shared::get();
		check(g.factory() && g.dwrite() && g.wic(), "d2d factories");
		check(g.device() && g.d3d_device(), "d2d shared device");
		check(g.is_warp() || g.adapter_luid() != 0, "d2d adapter LUID");
		check(g.max_bitmap_size() >= 4096, "d2d max bitmap size");

		ID2D1DeviceContext5* dc = g.thread_context();
		check(dc && dc == g.thread_context(), "d2d thread context reused");
		check(g.generation_of(dc) == g.generation(), "d2d context generation");

		uint64_t gen = 0;
		ComPtr<ID2D1DeviceContext5> other = g.new_context(&gen);

		check(other && gen == g.generation() && g.generation_of(other.Get()) == gen, "d2d new context generation");

		ID2D1DeviceContext5* elsewhere = nullptr;
		std::thread([&] { elsewhere = g.thread_context(); }).join();
		check(elsewhere && elsewhere != dc, "d2d context per thread");

		// a lost device: a new generation, new contexts on a new device; a stale generation changes nothing
		ComPtr<ID3D11Device> before = g.d3d_device();

		g.device_lost(gen);
		check(g.generation() == gen + 1, "d2d device_lost bumps the generation");

		g.device_lost(gen);
		check(g.generation() == gen + 1, "d2d device_lost of an old generation is ignored");
		check(g.generation_of(other.Get()) == 0, "d2d old context is stale");

		ID2D1DeviceContext5* fresh = g.thread_context();
		check(fresh && g.generation_of(fresh) == g.generation(), "d2d thread context remade");
		check(g.d3d_device() && g.d3d_device().Get() != before.Get(), "d2d new D3D11 device");

		uint64_t local = 0;
		uint64_t non_local = 0;
		g.gpu_memory(local, non_local);
		check(local + non_local > 0 || g.is_warp(), "d2d GPU memory");

		g.trim(0);

		uint32_t px[4 * 4] = {};
		bool drawn = g.paint_pixels(px, 4, 4, [](ID2D1DeviceContext5* soft) { soft->Clear(D2D1::ColorF(0, 0, 1, 1)); });
		check(drawn && px[0] == 0xFF0000FFu && px[15] == 0xFF0000FFu, "d2d paint_pixels");
		check(!g.paint_pixels(nullptr, 4, 4, [](ID2D1DeviceContext5*) {}), "d2d paint_pixels without pixels");
	}

	struct test_source : video_source
	{
			frame_slot slot;
			double drawn_w = 0;

			bool take_frame() override { return false; }

			bool frame_ready() const override { return slot.texture != nullptr; }

			video_frame current_frame() override { return slot.frame(); }

			void keep_view(ID3D11Texture2D* t, ComPtr<IUnknown> v) override { slot.keep_view(t, std::move(v)); }

			void drawn_at(double w, double) override { drawn_w = w; }
	};

	void test_video_source()
	{
		d2d::shared& g = d2d::shared::get();
		test_source s;

		uint32_t px[8 * 4];
		for(auto& p : px)
			p = 0xFF00FF00u;

		check(s.slot.upload(8, 4, px, 8 * 4) && s.slot.width() == 8 && s.slot.height() == 4, "d2d frame_slot upload");
		check(s.slot.generation == g.generation(), "d2d frame_slot generation");

		ID3D11Texture2D* first = s.slot.texture.Get();

		for(auto& p : px)
			p = 0xFFFF0000u;

		check(s.slot.upload(8, 4, px, 8 * 4) && s.slot.texture.Get() == first, "d2d frame_slot reuses its texture");

		ID2D1DeviceContext5* dc = g.thread_context();
		const uint64_t gen = g.generation_of(dc);
		std::unique_ptr<draw::context> c = draw::d2d::wrap(dc);
		draw::bitmap_ptr b = draw::video_bitmap(*c, s);
		ID2D1Bitmap1* native = b ? draw::d2d::native(*b) : nullptr;

		check(native && native->GetPixelSize().width == 8 && s.slot.view, "d2d video_bitmap keeps its view");
		check(native && draw::d2d::native(*draw::video_bitmap(*c, s)) == native, "d2d video_bitmap reuses the view");

		s.slot.generation = gen + 1;
		check(!draw::video_bitmap(*c, s), "d2d video_bitmap: none for another generation");
		s.slot.generation = gen;
		check(native && read_pixel(dc, native, 3, 2) == 0xFFFF0000u, "d2d video_bitmap shows the uploaded pixels");

		check(s.slot.upload(16, 4, nullptr, 64) == false, "d2d frame_slot upload without pixels");

		uint32_t big[16 * 4] = {};

		check(s.slot.upload(16, 4, big, 64) && s.slot.texture.Get() != first && !s.slot.view, "d2d frame_slot: a new size, a new texture");

		ComPtr<ID2D1Bitmap1> target;
		dc->CreateBitmap(
			D2D1::SizeU(32, 32), nullptr, 0,
			D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE)),
			&target);

		dc->SetTarget(target.Get());
		dc->BeginDraw();
		dc->SetTransform(D2D1::Matrix3x2F::Scale(2, 2));

		draw::draw_video(*c, s, {0, 0, 10, 5});

		dc->EndDraw();
		dc->SetTarget(nullptr);

		check(s.drawn_w == 20, "d2d draw_video reports the device px drawn");
	}

	void test_window_surface()
	{
		window_options o;
		o.width = 320;
		o.height = 200;
		o.title = L"YurbaDisplay D2D";

		auto w = window::create(o, nullptr);
		if(!w) return check(false, "d2d: window");

		d2d::window_surface s(w->hwnd());

		check(s.begin_draw() == nullptr && !s.present(), "d2d surface: nothing before prepare");
		check(s.prepare(200, 100) && s.frame() && s.width() == 200 && s.height() == 100 && !s.complete(), "d2d surface prepare");

		ID2D1DeviceContext5* dc = s.begin_draw();
		check(dc != nullptr, "d2d surface begin_draw");
		if(!dc) return;

		dc->Clear(D2D1::ColorF(1, 0, 0, 1));
		fill(dc, D2D1::RectF(0, 0, 200, 10), D2D1::ColorF(0, 1, 0, 1));

		check(s.end_draw(), "d2d surface end_draw");
		s.set_complete();

		ID2D1DeviceContext5* tc = d2d::shared::get().thread_context();

		check(read_pixel(tc, s.frame(), 5, 50) == 0xFFFF0000u, "d2d surface frame reads red");
		check(read_pixel(tc, s.frame(), 5, 5) == 0xFF00FF00u, "d2d surface frame reads the green strip");

		bool overlaid = false;
		s.set_overlay([&](ID2D1DeviceContext5*, ID2D1Bitmap1* frame) { overlaid = frame == s.frame(); });

		check(s.present() && overlaid, "d2d surface present with overlay");

		// the frame moves down 20 px: the green strip is at 20..30
		check(s.scroll(0, 20), "d2d surface scroll");
		check(read_pixel(tc, s.frame(), 5, 25) == 0xFF00FF00u, "d2d surface scrolled content");
		check(!s.scroll(0, 500), "d2d surface: no scroll past the frame");

		// a larger frame keeps what was drawn
		check(s.prepare(300, 150) && !s.complete(), "d2d surface grows");
		check(read_pixel(tc, s.frame(), 5, 25) == 0xFF00FF00u, "d2d surface keeps the old frame when growing");

		dc = s.begin_draw();
		if(dc) dc->Clear(D2D1::ColorF(0, 0, 1, 1));
		check(dc && s.end_draw() && s.present(), "d2d surface present after resize");

		// a lost device: the next prepare remakes everything
		d2d::shared::get().device_lost(d2d::shared::get().generation());
		check(s.prepare(300, 150) && !s.complete(), "d2d surface remade after a lost device");

		dc = s.begin_draw();
		if(dc) dc->Clear(D2D1::ColorF(1, 1, 1, 1));
		check(dc && s.end_draw() && s.present(), "d2d surface presents on the new device");

		uint32_t need_w = 100;
		uint32_t need_h = 100;
		uint32_t bw = 1u << 20;
		uint32_t bh = 1u << 20;

		yurba::display::d3d11::fit_swap_size(w->hwnd(), need_w, need_h, bw, bh);

		check(bw >= need_w && bh >= need_h && bw < (1u << 20) && bh < (1u << 20), "fit_swap_size stops at the monitor");
	}
} // namespace

void test_d2d()
{
	test_shared();
	test_video_source();
	test_window_surface();
}
