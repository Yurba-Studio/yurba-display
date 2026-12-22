// Called from display_test.cpp.
#include <yurba/display/draw.h>
#include <yurba/display/video.h>
#include <yurba/display/window.h>
#include "../src/draw/d2d/native.h"
#include "../src/draw/gpu/gpu.h"
#include "../src/draw/raster.h"
#include "../src/draw/cpu/cpu.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <sstream>
#include <string>
#include <vector>

using namespace yurba::display;

// display_test.cpp's
void gpu_check(bool ok, const char* what);
#define check gpu_check

namespace
{
	constexpr uint32_t k_width = 320;
	constexpr uint32_t k_height = 240;

	draw::paint linear_paint()
	{
		draw::paint p;
		p.kind = draw::paint::linear;
		p.start = {20, 0};
		p.end = {140, 0};
		p.stops = {{0, draw::color::rgb(0xff0000)}, {0.5f, draw::color::rgb(0xffff00)}, {1, draw::color::rgb(0x0000ff)}};
		return p;
	}

	draw::paint radial_paint()
	{
		draw::paint p;
		p.kind = draw::paint::radial;
		p.center = {240, 60};
		p.origin_offset = {10, -10};
		p.rx = 50;
		p.ry = 35;
		p.stops = {{0, draw::color::rgb(0xffffff)}, {1, draw::color::rgb(0x008000)}};
		return p;
	}

	draw::path star(float cx, float cy, float r)
	{
		draw::path p;
		for(int i = 0; i < 5; ++i)
		{
			const float a = -1.5708f + i * 2.5133f;
			const draw::point v = {cx + r * std::cos(a), cy + r * std::sin(a)};
			if(i == 0)
				p.move_to(v);
			else
				p.line_to(v);
		}

		p.close();
		return p;
	}

	// 80 by 60 premultiplied pixels: a gradient with a hole, or a soft round mask
	draw::bitmap_ptr test_bitmap(draw::context& c, bool mask)
	{
		std::vector<uint32_t> px(80 * 60);
		for(int y = 0; y < 60; ++y)
		{
			for(int x = 0; x < 80; ++x)
			{
				const float dx = (x - 40) / 30.0f;
				const float dy = (y - 30) / 22.0f;
				const float d = std::sqrt(dx * dx + dy * dy);

				float a = mask ? std::clamp(1.2f - d, 0.0f, 1.0f) : (d < 0.35f ? 0.0f : 0.9f);
				const float r = x / 79.0f;
				const float g = y / 59.0f;
				const float b = 1 - r;
				if(mask) a = std::round(a * 255) / 255;

				const auto byte = [](float v)
				{
					return static_cast<uint32_t>(std::lround(std::clamp(v, 0.0f, 1.0f) * 255));
				};
				px[y * 80 + x] = byte(a) << 24 | byte(r * a) << 16 | byte(g * a) << 8 | byte(b * a);
			}
		}

		return c.create_bitmap(80, 60, {}, px.data(), 80 * 4);
	}

	// effect graphs: blurs, a drop shadow, a colour matrix, opacity and crop, alpha mask, blends, a turn
	void effects(draw::context& c)
	{
		c.clear(draw::color::rgb(0xf8f8f8));
		c.fill_rect({0, 160, 320, 240}, linear_paint());

		draw::bitmap_ptr src = test_bitmap(c, false);
		draw::bitmap_ptr mask = test_bitmap(c, true);
		if(!src || !mask) return;

		const auto at = [&](const draw::effect_ptr& e, float x, float y, draw::composite mode = draw::composite::source_over)
		{
			const draw::point p = {x, y};
			if(e) c.draw_image(*e, &p, nullptr, draw::interpolation::nearest, mode);
		};

		draw::effect_ptr soft = c.create_effect(draw::effect::kind::gaussian_blur);
		soft->set_input(0, src.get());
		soft->set_blur(4);
		at(soft, 10, 10);

		draw::effect_ptr hard = c.create_effect(draw::effect::kind::gaussian_blur);
		hard->set_input(0, src.get());
		hard->set_blur(3);
		hard->set_hard_border(true);
		at(hard, 120, 10);

		draw::effect_ptr shadow = c.create_effect(draw::effect::kind::shadow);
		shadow->set_input(0, src.get());
		shadow->set_blur(3);
		shadow->set_shadow_color(draw::color::rgb(0x202060, 0.8f));

		draw::effect_ptr move = c.create_effect(draw::effect::kind::affine);
		move->set_input(0, shadow.get());
		move->set_affine(draw::matrix::translation(5, 6), draw::interpolation::linear);

		draw::effect_ptr over = c.create_effect(draw::effect::kind::composite);
		over->set_input(0, move.get());
		over->set_input(1, src.get());
		at(over, 220, 10);

		const float sepia[20] = {0.393f, 0.349f, 0.272f, 0, 0.769f, 0.686f, 0.534f, 0, 0.189f, 0.168f,
		                         0.131f, 0,      0,      0, 0,      1,      0.05f,  0, 0,      0};
		draw::effect_ptr tone = c.create_effect(draw::effect::kind::color_matrix);
		tone->set_input(0, src.get());
		tone->set_color_matrix(sepia, true);
		at(tone, 10, 90);

		draw::effect_ptr fade = c.create_effect(draw::effect::kind::opacity);
		fade->set_input(0, src.get());
		fade->set_opacity(0.5f);

		draw::effect_ptr crop = c.create_effect(draw::effect::kind::crop);
		crop->set_input(0, fade.get());
		crop->set_crop({10, 5, 70, 50});
		at(crop, 120, 90);

		draw::effect_ptr masked = c.create_effect(draw::effect::kind::alpha_mask);
		masked->set_input(0, src.get());
		masked->set_input(1, mask.get());
		at(masked, 220, 90);

		const draw::blend_mode modes[] = {draw::blend_mode::multiply, draw::blend_mode::hue, draw::blend_mode::soft_light};
		for(int k = 0; k < 3; ++k)
		{
			draw::effect_ptr blend = c.create_effect(draw::effect::kind::blend);
			blend->set_input(0, mask.get());
			blend->set_input(1, src.get());
			blend->set_blend(modes[k]);
			// Direct2D gives a blend no bounds of its own
			const draw::point p = {10 + 75.0f * k, 165};
			const draw::rect whole = {0, 0, 80, 60};
			c.draw_image(*blend, &p, &whole, draw::interpolation::nearest, draw::composite::bounded_source_copy);
		}

		draw::effect_ptr turn = c.create_effect(draw::effect::kind::affine);
		turn->set_input(0, src.get());
		turn->set_affine(draw::matrix::rotation(15, {40, 30}), draw::interpolation::linear);
		at(turn, 240, 170);
	}

	// the effects of SVG filters, and a picture drawn in the middle of a frame under a layer
	void filter_effects(draw::context& c)
	{
		c.clear(draw::color::rgb(0xf8f8f8));

		draw::bitmap_ptr src = test_bitmap(c, false);
		draw::bitmap_ptr mask = test_bitmap(c, true);
		if(!src || !mask) return;

		const draw::rect whole = {0, 0, 80, 60};
		const auto at = [&](const draw::effect_ptr& e, float x, float y)
		{
			const draw::point p = {x, y};
			if(e) c.draw_image(*e, &p, &whole, draw::interpolation::nearest, draw::composite::source_over);
		};

		for(int k = 0; k < 2; ++k)
		{
			draw::effect_ptr blur = c.create_effect(draw::effect::kind::directional_blur);
			blur->set_input(0, src.get());
			blur->set_blur(5);
			blur->set_vertical(k == 1);
			at(blur, 10 + 100.0f * k, 10);

			draw::effect_ptr shape = c.create_effect(draw::effect::kind::morphology);
			shape->set_input(0, mask.get());
			shape->set_morphology(4, 2, k == 1);
			at(shape, 10 + 100.0f * k, 85);
		}

		float tables[4][256];
		for(int i = 0; i < 256; ++i)
		{
			const float v = i / 255.0f;
			tables[0][i] = 1 - v;
			tables[1][i] = std::sqrt(v);
			tables[2][i] = v < 0.5f ? 0.2f : 0.9f;
			tables[3][i] = v * 0.8f;
		}

		draw::effect_ptr transfer = c.create_effect(draw::effect::kind::table_transfer);
		transfer->set_input(0, src.get());
		transfer->set_tables(tables);
		at(transfer, 220, 10);

		const float k[4] = {0.5f, 0.4f, 0.3f, 0};
		draw::effect_ptr mixed = c.create_effect(draw::effect::kind::arithmetic);
		mixed->set_input(0, mask.get());
		mixed->set_input(1, src.get());
		mixed->set_arithmetic(k);
		at(mixed, 220, 85);

		draw::layer faded;
		faded.opacity = 0.7f;
		c.push_layer(faded);
		c.fill_rect({10, 160, 160, 230}, draw::paint::of(draw::color::rgb(0x3060c0)));
		c.set_transform(draw::matrix::translation(60, 160));
		const draw::bitmap_ptr drawn =
			c.create_drawn_bitmap(80, 60,
		                          [&](draw::context& in)
		                          {
									  in.fill_path(star(40, 30, 30), linear_paint());
									  const draw::bitmap_ptr deeper = in.create_drawn_bitmap(
										  20, 20, [](draw::context& d) { d.fill_ellipse({10, 10}, 9, 9, radial_paint()); });
									  if(deeper) in.draw_bitmap(*deeper, {50, 35, 70, 55});
								  });
		if(drawn) c.draw_bitmap(*drawn, {0, 0, 80, 60}, 1, draw::interpolation::nearest);
		c.set_transform({});
		c.fill_rect({130, 200, 180, 235}, draw::paint::of(draw::color::rgb(0xc03030)));
		c.pop_layer();
	}

	// layers clipped by a mask, faded, nested, started from what is under them, kept to a content rectangle
	void layers(draw::context& c)
	{
		c.clear(draw::color::rgb(0xf0f0f0));
		c.fill_rect({0, 0, 320, 40}, linear_paint());

		const draw::path round = draw::path::from_rounded_rect({10, 10, 150, 110}, 24, 24);
		draw::layer clipped;
		clipped.mask = &round;
		c.push_layer(clipped);
		c.fill_rect({0, 0, 160, 120}, draw::paint::of(draw::color::rgb(0x3060c0)));
		c.fill_path(star(80, 60, 50), draw::paint::of(draw::color::rgb(0xe0a020)));
		c.pop_layer();

		draw::layer faded;
		faded.opacity = 0.5f;
		c.push_layer(faded);
		c.fill_rect({170, 10, 250, 90}, draw::paint::of(draw::color::rgb(0xc03030)));
		c.fill_rect({210, 50, 300, 110}, draw::paint::of(draw::color::rgb(0x208040)));

		const draw::path inner = star(240, 70, 35);
		draw::layer nested;
		nested.mask = &inner;
		nested.opacity = 0.8f;
		c.push_layer(nested);
		c.fill_rect({200, 30, 280, 110}, radial_paint());
		c.pop_layer();
		c.pop_layer();

		const draw::path turned = draw::path::from_rect({-40, -25, 40, 25});
		draw::layer rotated;
		rotated.mask = &turned;
		rotated.mask_transform = draw::matrix::rotation(20) * draw::matrix::translation(80, 170);
		draw::paint fade = draw::paint::of(draw::color::rgb(0x000000, 0.75f));
		rotated.opacity_paint = &fade;
		c.push_layer(rotated);
		c.fill_rect({20, 120, 140, 220}, draw::paint::of(draw::color::rgb(0x8040a0)));
		c.pop_layer();

		draw::layer behind;
		behind.from_background = true;
		behind.content = {170, 120, 300, 220};
		c.push_layer(behind);
		c.fill_ellipse({235, 170}, 70, 40, draw::paint::of(draw::color::rgb(0x2090d0, 0.6f)));
		c.pop_layer();
	}

	void paths(draw::context& c)
	{
		c.clear(draw::color::rgb(0xffffff));

		draw::path nonzero = star(50, 50, 40);
		c.fill_path(nonzero, draw::paint::of(draw::color::rgb(0x3060c0)));

		draw::path even_odd = star(140, 50, 40);
		even_odd.set_fill_rule(draw::fill_rule::even_odd);
		c.fill_path(even_odd, draw::paint::of(draw::color::rgb(0xc03030, 0.8f)));

		draw::path curve;
		curve.move_to({200, 90});
		curve.cubic_to({210, 10}, {290, 10}, {300, 90});
		curve.arc_to({250, 90}, {25, 15}, 0, true, false);
		curve.close();
		c.fill_path(curve, linear_paint());

		const std::vector<draw::path> rings = {draw::path::from_ellipse({60, 150}, 40, 30), draw::path::from_ellipse({60, 150}, 20, 15)};
		c.fill_path(draw::path::from_group(rings, draw::fill_rule::even_odd), radial_paint());

		draw::path wave;
		wave.move_to({120, 160});
		wave.cubic_to({150, 110}, {170, 210}, {200, 160});
		wave.cubic_to({230, 110}, {250, 210}, {280, 160});
		c.stroke_path(wave, draw::paint::of(draw::color::rgb(0x208040)), 6);

		draw::stroke dashed;
		dashed.dashes = {2, 1};
		dashed.start = draw::cap::round;
		dashed.end = draw::cap::round;
		dashed.dash_cap = draw::cap::round;
		c.stroke_path(wave.transformed(draw::matrix::translation(0, 40)), draw::paint::of(draw::color::rgb(0x000000)), 3, &dashed);

		draw::stroke round_join;
		round_join.line_join = draw::join::round;
		c.stroke_path(star(340, 60, 40), draw::paint::of(draw::color::rgb(0x8040a0, 0.7f)), 5, &round_join);

		c.set_transform(draw::matrix::rotation(15) * draw::matrix::translation(320, 130));
		c.fill_path(star(0, 40, 35), draw::paint::of(draw::color::rgb(0xe08020)));
		c.draw_line({-30, 90}, {60, 90}, draw::paint::of(draw::color::rgb(0x202020)), 2, nullptr);
		c.set_transform({});
	}

	draw::bitmap_ptr make_picture(draw::context& c);

	void shapes(draw::context& c)
	{
		draw::bitmap_ptr picture = make_picture(c);

		c.clear(draw::color::rgb(0xf0f0f0));
		c.fill_rect({10.5f, 10.25f, 60.75f, 40}, draw::paint::of(draw::color::rgb(0x2050c0)));
		c.fill_rect({20, 50, 140, 90}, linear_paint());
		c.fill_rounded_rect({160, 20, 310, 100}, 12, 12, radial_paint());
		c.stroke_rect({15, 100, 75, 150}, draw::paint::of(draw::color::rgb(0x000000, 0.7f)), 3);
		c.stroke_rounded_rect({90, 100, 170, 150}, 10, 6, draw::paint::of(draw::color::rgb(0xc02020)), 2);
		c.fill_ellipse({220, 130}, 30, 20, draw::paint::of(draw::color::rgb(0x8020a0, 0.6f)));

		// a path in the middle of the batch goes to Direct2D in order
		draw::path tri;
		tri.move_to({250, 150});
		tri.line_to({300, 150});
		tri.line_to({275, 110});
		tri.close();
		c.fill_path(tri, draw::paint::of(draw::color::rgb(0x00a0a0)));
		c.fill_rect({270, 130, 310, 160}, draw::paint::of(draw::color::rgb(0xffa000, 0.5f)));

		c.push_clip({30, 165, 100, 200});
		c.fill_rounded_rect({20, 160, 120, 230}, 20, 20, draw::paint::of(draw::color::rgb(0x40a040)));
		c.pop_clip();

		c.set_transform(draw::matrix::rotation(20, {170, 195}));
		c.fill_rect({140, 175, 200, 215}, draw::paint::of(draw::color::rgb(0x205080)));
		c.set_transform({});

		if(picture)
		{
			c.draw_bitmap(*picture, {220, 170, 300, 230}, 0.8f);
			c.draw_bitmap(*picture, {120, 205, 136, 221}, 1, draw::interpolation::nearest);
		}
	}

	draw::bitmap_ptr make_picture(draw::context& c)
	{
		std::vector<uint32_t> px(8 * 8);
		for(uint32_t y = 0; y < 8; ++y)
			for(uint32_t x = 0; x < 8; ++x)
				px[y * 8 + x] = ((x + y) & 1) ? 0xFFFF8000u : 0xFF0040C0u;

		return c.create_bitmap(8, 8, {}, px.data(), 8 * 4);
	}

	struct text
	{
			Microsoft::WRL::ComPtr<IDWriteFontFace> face;
			std::vector<uint16_t> glyphs;
			std::vector<float> advances;
	};

	text shape_text(const wchar_t* family, const wchar_t* s, float em)
	{
		text t;
		IDWriteFactory5* dw = d2d::shared::get().dwrite();
		Microsoft::WRL::ComPtr<IDWriteFontCollection> fonts;
		Microsoft::WRL::ComPtr<IDWriteFontFamily> fam;
		Microsoft::WRL::ComPtr<IDWriteFont> font;
		UINT32 index = 0;
		BOOL exists = FALSE;

		if(!dw || FAILED(dw->GetSystemFontCollection(&fonts)) || FAILED(fonts->FindFamilyName(family, &index, &exists)) || !exists ||
		   FAILED(fonts->GetFontFamily(index, &fam)) ||
		   FAILED(fam->GetFirstMatchingFont(DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STRETCH_NORMAL, DWRITE_FONT_STYLE_NORMAL, &font)) ||
		   FAILED(font->CreateFontFace(&t.face)))
			return {};

		std::vector<UINT32> points;
		for(const wchar_t* p = s; *p; ++p)
			points.push_back(*p);

		t.glyphs.resize(points.size());
		t.face->GetGlyphIndices(points.data(), static_cast<UINT32>(points.size()), t.glyphs.data());

		std::vector<DWRITE_GLYPH_METRICS> metrics(points.size());
		DWRITE_FONT_METRICS fm;
		t.face->GetMetrics(&fm);
		t.face->GetDesignGlyphMetrics(t.glyphs.data(), static_cast<UINT32>(t.glyphs.size()), metrics.data());

		for(const DWRITE_GLYPH_METRICS& m : metrics)
			t.advances.push_back(m.advanceWidth * em / fm.designUnitsPerEm);

		return t;
	}

	void draw_text(draw::context& c, const text& t, float em, draw::point at, const draw::color& col, uint8_t bidi = 0)
	{
		draw::glyph_run run;
		run.face = t.face.Get();
		run.em = em;
		run.bidi_level = bidi;
		run.count = static_cast<uint32_t>(t.glyphs.size());
		run.glyphs = t.glyphs.data();
		run.advances = t.advances.data();

		c.draw_glyphs(at, run, draw::paint::of(col), col);
	}

	// grayscale and ClearType, dark on light and light on dark, fractional origins, a scale, right to left
	void texts(draw::context& c)
	{
		const wchar_t* s = L"Hamburgefonstiv 0123 Wxyz";

		c.clear(draw::color::rgb(0xffffff));
		c.fill_rect({0, 150, 320, 240}, draw::paint::of(draw::color::rgb(0x202830)));

		const text t12 = shape_text(L"Segoe UI", s, 12);
		const text t16 = shape_text(L"Arial", s, 16);
		const text t9 = shape_text(L"Segoe UI", s, 9);
		if(!t12.face || !t16.face || !t9.face) return;

		c.set_text_antialias(draw::text_antialias::grayscale);
		draw_text(c, t12, 12, {4, 16}, draw::color::rgb(0x000000));
		draw_text(c, t12, 12, {4.3f, 32.6f}, draw::color::rgb(0x103080));
		draw_text(c, t16, 16, {4.55f, 54}, draw::color::rgb(0xc02020, 0.7f));
		draw_text(c, t9, 9, {4.8f, 68.25f}, draw::color::rgb(0x404040));
		draw_text(c, t12, 12, {316, 84}, draw::color::rgb(0x000000), 1);

		c.set_text_antialias(draw::text_antialias::cleartype);
		draw_text(c, t12, 12, {4, 102}, draw::color::rgb(0x000000));
		draw_text(c, t16, 16, {4.4f, 122.3f}, draw::color::rgb(0x207020));
		draw_text(c, t9, 9, {4.7f, 138}, draw::color::rgb(0x606060));
		draw_text(c, t12, 12, {4.2f, 168}, draw::color::rgb(0xffffff));
		draw_text(c, t16, 16, {4, 190.5f}, draw::color::rgb(0xffd040));

		c.set_text_antialias(draw::text_antialias::grayscale);
		draw_text(c, t12, 12, {4.1f, 208}, draw::color::rgb(0xe0e0e0));

		c.set_transform(draw::matrix::scale(1.5f, 1.5f));
		draw_text(c, t9, 9, {3, 155.3f}, draw::color::rgb(0xffffff));
		c.set_transform({});

		c.set_text_antialias(draw::text_antialias::aliased);
		draw_text(c, t12, 12, {180, 16}, draw::color::rgb(0x000000));
	}

	// gradients with more stops than one ramp row holds: hard stripes and a smooth run; Direct2D softens the stripes' edges
	// over a pixel
	void many_stops(draw::context& c)
	{
		c.clear(draw::color::rgb(0xffffff));

		draw::paint stripes;
		stripes.kind = draw::paint::linear;
		stripes.start = {0, 0};
		stripes.end = {300, 0};
		for(int k = 0; k < 50; ++k)
		{
			const float from = k / 50.0f;
			const float to = (k + 1) / 50.0f;
			const draw::color col = draw::color::rgb(k % 2 ? 0x2060c0 : 0xe0a020);
			stripes.stops.push_back({from, col});
			stripes.stops.push_back({to, col});
		}

		c.fill_rect({10, 10, 310, 110}, stripes);

		draw::paint smooth;
		smooth.kind = draw::paint::radial;
		smooth.center = {160, 175};
		smooth.rx = 150;
		smooth.ry = 60;
		for(int k = 0; k <= 300; ++k)
		{
			const float t = k / 300.0f;
			smooth.stops.push_back({t, draw::color{t, 0.5f + 0.5f * std::sin(t * 12), 1 - t, 1}});
		}

		c.fill_rect({10, 120, 310, 230}, smooth);
	}

	// blurs over 256 pixels a side on the test picture scaled up 4x; Direct2D shrinks such blurs and is off the exact one by
	// about 2 levels, ours by under 0.5
	void large_blurs(draw::context& c)
	{
		c.clear(draw::color::rgb(0xffffff));

		draw::bitmap_ptr src = test_bitmap(c, false);
		if(!src) return;

		draw::effect_ptr big = c.create_effect(draw::effect::kind::affine);
		big->set_input(0, src.get());
		big->set_affine(draw::matrix::scale(4, 4), draw::interpolation::linear);

		const auto blur = [&](draw::effect::kind k, float sigma, bool hard)
		{
			draw::effect_ptr e = c.create_effect(k);
			e->set_input(0, big.get());
			e->set_blur(sigma);
			e->set_hard_border(hard);
			if(k == draw::effect::kind::shadow) e->set_shadow_color(draw::color::rgb(0x202060, 0.8f));
			return e;
		};

		const draw::effect_ptr blurs[] = {blur(draw::effect::kind::gaussian_blur, 100, false),
		                                  blur(draw::effect::kind::gaussian_blur, 300, false),
		                                  blur(draw::effect::kind::shadow, 120, false)};
		for(int k = 0; k < 3; ++k)
		{
			const float x = static_cast<float>(k * 110);
			c.push_clip({x, 0, x + 100, 240}, true);
			const draw::point at = {x - 100, 0};
			c.draw_image(*blurs[k], &at, nullptr, draw::interpolation::nearest, draw::composite::source_over);
			c.pop_clip();
		}
	}

	// a conic gradient made of Coons patches: quarter turns from the centre; Direct2D's own cells are off the exact colours
	// by 1-3 levels, ours by under 1
	void mesh(draw::context& c)
	{
		c.clear(draw::color::rgb(0xffffff));

		const draw::color stops[] = {draw::color::rgb(0xe03020), draw::color::rgb(0x20a040), draw::color::rgb(0x2040e0),
		                             draw::color::rgb(0xe0c020), draw::color::rgb(0xe03020)};
		std::vector<draw::coons_patch> patches;

		const float radius = 220;
		for(int k = 0; k < 4; ++k)
		{
			const float a0 = k * 3.14159265f / 2;
			const float a1 = (k + 1) * 3.14159265f / 2;
			const float h = 4.0f / 3 * std::tan((a1 - a0) / 4);
			const draw::point p0 = {radius * std::cos(a0), radius * std::sin(a0)};
			const draw::point p3 = {radius * std::cos(a1), radius * std::sin(a1)};
			const draw::point p1 = {p0.x - h * p0.y, p0.y + h * p0.x};
			const draw::point p2 = {p3.x + h * p3.y, p3.y - h * p3.x};
			const auto third = [](draw::point a, draw::point b, float t)
			{
				return draw::point{a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t};
			};

			draw::coons_patch patch;
			const draw::point o = {0, 0};
			const draw::point ps[12] = {o,  third(o, p0, 1.0f / 3), third(o, p0, 2.0f / 3), p0, p1, p2,
			                            p3, third(p3, o, 1.0f / 3), third(p3, o, 2.0f / 3), o,  o,  o};
			std::copy(std::begin(ps), std::end(ps), patch.p);
			patch.corner[0] = stops[k];
			patch.corner[1] = stops[k];
			patch.corner[2] = stops[k + 1];
			patch.corner[3] = stops[k + 1];
			patch.antialiased[1] = false;
			patch.antialiased[2] = false;
			patch.antialiased[3] = false;
			patches.push_back(patch);
		}

		c.push_clip({10, 10, 310, 230}, true);
		c.set_transform(draw::matrix::translation(160, 120));
		c.draw_gradient_mesh(patches);
		c.set_transform({});
		c.pop_clip();
	}

	// an image drawn in each Porter-Duff mode over shapes, every one in a clip of its own
	void composites(draw::context& c)
	{
		c.clear(draw::color::rgb(0xffffff, 0));

		draw::bitmap_ptr picture = test_bitmap(c, false);
		if(!picture) return;

		const draw::composite modes[] = {draw::composite::destination_over,
		                                 draw::composite::source_in,
		                                 draw::composite::destination_in,
		                                 draw::composite::source_out,
		                                 draw::composite::destination_out,
		                                 draw::composite::source_atop,
		                                 draw::composite::destination_atop,
		                                 draw::composite::xor_,
		                                 draw::composite::plus,
		                                 draw::composite::source_copy};

		for(int k = 0; k < 10; ++k)
		{
			const float x = static_cast<float>(k % 5 * 64);
			const float y = static_cast<float>(k / 5 * 110);
			c.push_clip({x, y, x + 62, y + 100}, true);
			c.fill_rounded_rect({x + 4, y + 10, x + 56, y + 70}, 14, 14, draw::paint::of(draw::color::rgb(0x2080c0, 0.8f)));

			const draw::point at = {x + 10, y + 30};
			c.draw_image(*picture, &at, nullptr, draw::interpolation::linear, modes[k]);
			c.pop_clip();
		}
	}

	// what the gpu backend once left to Direct2D: min and max blends, a gradient opacity paint, an aliased mask, turned
	// content bounds, mask_invert, hairlines and an image under a turn
	void standalone(draw::context& c)
	{
		c.clear(draw::color::rgb(0xd0e0f0));

		draw::bitmap_ptr picture = test_bitmap(c, false);
		if(!picture) return;

		c.set_primitive_blend(draw::primitive_blend::min);
		c.fill_rect({10, 10, 70, 50}, draw::paint::of(draw::color::rgb(0x80ff40)));
		c.set_primitive_blend(draw::primitive_blend::max);
		c.fill_rounded_rect({80, 10, 140, 50}, 8, 8, draw::paint::of(draw::color::rgb(0x2040ff)));
		c.set_primitive_blend(draw::primitive_blend::source_over);

		draw::layer graded;
		draw::paint fade = linear_paint();
		fade.stops = {{0, draw::color::rgb(0x000000, 1)}, {1, draw::color::rgb(0x000000, 0.1f)}};
		fade.start = {150, 0};
		fade.end = {310, 0};
		graded.opacity_paint = &fade;
		c.push_layer(graded);
		c.fill_rect({150, 10, 310, 60}, draw::paint::of(draw::color::rgb(0xc03030)));
		c.pop_layer();

		const draw::path inner = star(40, 110, 35);
		draw::layer aliased;
		aliased.mask = &inner;
		aliased.mask_aliased = true;
		c.push_layer(aliased);
		c.fill_rect({0, 70, 80, 150}, draw::paint::of(draw::color::rgb(0x208040)));
		c.pop_layer();

		c.set_transform(draw::matrix::rotation(25, {150, 110}));
		draw::layer bounded;
		bounded.content = {110, 85, 190, 135};
		c.push_layer(bounded);
		c.fill_rect({90, 70, 210, 150}, draw::paint::of(draw::color::rgb(0x8040a0)));
		c.pop_layer();

		const draw::point at = {230, 80};
		c.draw_image(*picture, &at, nullptr, draw::interpolation::linear, draw::composite::source_over);
		c.set_transform({});

		const draw::point inverted = {240, 100};
		c.draw_image(*picture, &inverted, nullptr, draw::interpolation::linear, draw::composite::mask_invert);

		draw::stroke hair;
		hair.hairline = true;
		c.set_transform(draw::matrix::scale(3, 3));
		c.draw_line({4, 55}, {40, 75}, draw::paint::of(draw::color::rgb(0x000000)), 1, &hair);
		c.set_transform({});
	}

	// cubic and high quality cubic images: a dot blown up, a picture made larger and smaller
	void scaled_images(draw::context& c)
	{
		c.clear(draw::color::rgb(0x000000));

		std::vector<uint32_t> dot(16 * 16, 0xff000000u);
		dot[8 * 16 + 8] = 0xffffffffu;
		draw::bitmap_ptr d = c.create_bitmap(16, 16, {}, dot.data(), 16 * 4);
		draw::bitmap_ptr picture = test_bitmap(c, false);
		if(!d || !picture) return;

		c.draw_bitmap(*d, {0, 0, 64, 64}, 1, draw::interpolation::cubic, nullptr);
		c.draw_bitmap(*d, {64, 0, 128, 64}, 1, draw::interpolation::high_quality_cubic, nullptr);
		c.draw_bitmap(*picture, {130, 0, 320, 142.5f}, 1, draw::interpolation::high_quality_cubic, nullptr);
		c.draw_bitmap(*picture, {0, 70, 40, 100}, 1, draw::interpolation::high_quality_cubic, nullptr);
		c.draw_bitmap(*picture, {50, 70, 74, 88}, 1, draw::interpolation::high_quality_cubic, nullptr);
		c.draw_bitmap(*picture, {0, 150, 56, 192}, 1, draw::interpolation::high_quality_cubic, nullptr);
		c.draw_bitmap(*picture, {60, 150, 116, 192}, 1, draw::interpolation::cubic, nullptr);
		c.draw_bitmap(*picture, {130, 150, 210, 210}, 0.7f, draw::interpolation::high_quality_cubic, nullptr);
	}

	// pattern paints extended each way, then the add and copy primitive blends
	void patterns(draw::context& c)
	{
		c.clear(draw::color::rgb(0xf0f0e0));

		draw::bitmap_ptr tile = test_bitmap(c, false);
		if(!tile) return;

		draw::paint p;
		p.kind = draw::paint::pattern;
		p.pattern_bitmap = tile;
		p.extend_x = draw::extend::wrap;
		p.extend_y = draw::extend::wrap;
		p.transform = draw::matrix::scale(0.7f, 0.7f) * draw::matrix::translation(10, 10);
		c.fill_rect({10, 10, 150, 110}, p);

		p.extend_x = draw::extend::mirror;
		p.extend_y = draw::extend::mirror;
		p.filter = draw::interpolation::nearest;
		p.transform = draw::matrix::translation(160, 10);
		c.set_transform(draw::matrix::rotation(8, {235, 60}));
		c.fill_rounded_rect({160.5f, 10, 310, 110}, 12, 12, p);
		c.set_transform({});

		p.extend_x = draw::extend::clamp;
		p.extend_y = draw::extend::wrap;
		p.filter = draw::interpolation::linear;
		p.opacity = 0.8f;
		p.transform = draw::matrix::rotation(15) * draw::matrix::translation(40, 130);
		c.fill_ellipse({80, 175}, 60, 50, p);

		c.set_primitive_blend(draw::primitive_blend::add);
		c.fill_rect({160, 120, 260, 200}, draw::paint::of(draw::color::rgb(0x803020, 0.5f)));
		c.set_primitive_blend(draw::primitive_blend::copy);
		c.fill_rounded_rect({200.3f, 150.6f, 300.2f, 230.4f}, 10, 10, draw::paint::of(draw::color::rgb(0x2040c0, 0.4f)));

		const draw::rect at = {230, 125, 310, 185};
		c.draw_bitmap(*tile, at, 0.8f, draw::interpolation::linear, nullptr);
		c.set_primitive_blend(draw::primitive_blend::source_over);
	}

	// sizes of headings, advances in 1/64 pixels with letter spacing
	void spaced_texts(draw::context& c)
	{
		c.clear(draw::color::rgb(0x0e0e14));
		float y = 24;
		for(const float em : {14.0f, 15.0f, 18.0f, 19.4f, 24.0f, 30.0f})
		{
			text t = shape_text(em == 15.0f || em == 24.0f ? L"Arial" : L"Segoe UI", L"Settings Display Sound", em);
			if(!t.face) return;

			for(float& a : t.advances)
				a = std::floor((a + em * 0.01f) * 64) / 64;

			c.set_text_antialias(em == 18.0f || em == 30.0f ? draw::text_antialias::cleartype : draw::text_antialias::grayscale);
			draw_text(c, t, em, {4, y}, draw::color::rgb(0xeef0f4));
			y += em + 12;
		}
	}

	// what the atlas can't hold: turned, mirrored and large text, text in a gradient, colour glyphs, a laid out line
	void more_texts(draw::context& c)
	{
		const wchar_t* s = L"Hamburgefonstiv 0123";
		c.clear(draw::color::rgb(0xffffff));

		const text t12 = shape_text(L"Segoe UI", s, 12);
		const text big = shape_text(L"Georgia", L"Ag", 190);
		const text emoji = shape_text(L"Segoe UI Emoji", L"\u2600\u2614\u263a", 20);
		if(!t12.face || !big.face) return;

		c.set_text_antialias(draw::text_antialias::grayscale);
		c.set_transform(draw::matrix::rotation(30) * draw::matrix::translation(20, 10));
		draw_text(c, t12, 12, {0, 12}, draw::color::rgb(0x000000));

		c.set_text_antialias(draw::text_antialias::cleartype);
		c.set_transform(draw::matrix::rotation(-12) * draw::matrix::translation(10, 150));
		draw_text(c, t12, 12, {0, 12}, draw::color::rgb(0x203080));

		c.set_transform({1, 0, -0.3f, 1, 150, 20});
		draw_text(c, t12, 12, {0, 12}, draw::color::rgb(0x000000));

		c.set_transform(draw::matrix::scale(-1, 1) * draw::matrix::translation(300, 40));
		draw_text(c, t12, 12, {0, 12}, draw::color::rgb(0x000000));
		c.set_transform({});

		draw::paint warm;
		warm.kind = draw::paint::linear;
		warm.start = {150, 70};
		warm.end = {300, 70};
		warm.stops = {{0, draw::color::rgb(0xc02020)}, {1, draw::color::rgb(0x2040c0)}};

		const text t16 = shape_text(L"Segoe UI", s, 16);
		draw::glyph_run run;
		run.face = t16.face.Get();
		run.em = 16;
		run.count = static_cast<uint32_t>(t16.glyphs.size());
		run.glyphs = t16.glyphs.data();
		run.advances = t16.advances.data();

		c.draw_glyphs({150, 80}, run, warm, draw::color::rgb(0xc02020));

		draw_text(c, big, 190, {120, 230}, draw::color::rgb(0x408040, 0.8f));

		if(emoji.face)
		{
			draw::glyph_run e;
			e.face = emoji.face.Get();
			e.em = 20;
			e.color = true;
			e.count = static_cast<uint32_t>(emoji.glyphs.size());
			e.glyphs = emoji.glyphs.data();
			e.advances = emoji.advances.data();
			c.draw_glyphs({10, 225}, e, draw::paint::of(draw::color::rgb(0x000000)), draw::color::rgb(0x000000));
		}

		IDWriteFactory5* dw = d2d::shared::get().dwrite();
		Microsoft::WRL::ComPtr<IDWriteTextFormat> format;
		Microsoft::WRL::ComPtr<IDWriteTextLayout> layout;
		const wchar_t* line = L"Laid out, underlined";
		const UINT32 length = static_cast<UINT32>(wcslen(line));
		const bool made = dw &&
		                  SUCCEEDED(dw->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
		                                                 DWRITE_FONT_STRETCH_NORMAL, 13, L"en-us", &format)) &&
		                  SUCCEEDED(dw->CreateTextLayout(line, length, format.Get(), 200, 40, &layout));
		if(made)
		{
			layout->SetUnderline(TRUE, {0, length});
			c.draw_text_layout({10, 180}, layout.Get(), draw::paint::of(draw::color::rgb(0x101010)));
		}
	}

	std::vector<uint8_t> render(draw::context& c, const std::function<void(draw::context&)>& scene)
	{
		draw::bitmap_options target;
		target.target = true;
		draw::bitmap_ptr frame = c.create_bitmap(k_width, k_height, target, nullptr, 0);
		if(!frame) return {};

		c.set_target(frame.get());
		c.begin_draw();
		scene(c);
		if(!c.end_draw()) return {};

		c.set_target(nullptr);

		draw::bitmap_options read;
		read.cpu_read = true;
		read.cannot_draw = true;
		draw::bitmap_ptr cpu = c.create_bitmap(k_width, k_height, read, nullptr, 0);
		if(!cpu || !cpu->copy_from(nullptr, *frame, nullptr)) return {};

		uint32_t pitch = 0;
		const uint8_t* p = cpu->map(pitch);
		if(!p) return {};

		std::vector<uint8_t> out(k_width * k_height * 4);
		for(uint32_t y = 0; y < k_height; ++y)
			std::memcpy(out.data() + y * k_width * 4, p + y * pitch, k_width * 4);

		cpu->unmap();
		return out;
	}

	// the scene drawn by a backend against Direct2D
	void compare(const char* backend, draw::context& other, const char* name, const std::function<void(draw::context&)>& scene,
	             double max_mean, size_t max_off)
	{
		std::unique_ptr<draw::context> d2d = draw::d2d::backend_device().new_context();
		if(!d2d) return check(false, "draw d2d: context");

		const std::vector<uint8_t> a = render(*d2d, scene);
		const std::vector<uint8_t> b = render(other, scene);

		if(a.empty() || b.size() != a.size()) return check(false, (std::string("draw ") + backend + ": both render").c_str());

		int worst = 0;
		size_t off = 0;
		double sum = 0;
		for(size_t i = 0; i < a.size(); ++i)
		{
			const int d = std::abs(int(a[i]) - int(b[i]));
			sum += d;
			if(d > 24) ++off;
			if(d > worst) worst = d;
		}

		const double mean = sum / a.size();
		std::printf("  draw %s vs d2d, %s: mean %.3f, max %d, %zu channels off by more than 24\n", backend, name, mean, worst, off);

		if(const char* dump = std::getenv("YURBA_DRAW_TEST_DUMP"))
		{
			for(int k = 0; k < 2; ++k)
			{
				const std::string path = std::string(dump) + "/" + name + "-" + (k ? backend : "d2d") + ".ppm";
				if(FILE* f = std::fopen(path.c_str(), "wb"))
				{
					std::fprintf(f, "P6 %u %u 255\n", k_width, k_height);

					const std::vector<uint8_t>& src = k ? b : a;
					for(size_t i = 0; i < src.size(); i += 4)
					{
						const uint8_t rgb[3] = {src[i + 2], src[i + 1], src[i]};
						std::fwrite(rgb, 1, 3, f);
					}

					std::fclose(f);
				}
			}
		}

		check(mean < max_mean && off <= max_off, (std::string("draw ") + backend + " matches d2d: " + name).c_str());
	}

	draw::box_shadow outer_shadow()
	{
		draw::box_shadow s;
		s.box = {{40, 30, 160, 110}, {{20, 20}, {0, 0}, {30, 15}, {10, 10}}};
		s.shape = {{48, 36, 168, 116}, {{20, 20}, {0, 0}, {30, 15}, {10, 10}}};
		s.sigma = 6;
		s.c = draw::color::rgb(0x000000, 0.6f);
		return s;
	}

	draw::box_shadow inset_shadow()
	{
		draw::box_shadow s;
		s.box = {{190, 30, 300, 110}, {{12, 12}, {12, 12}, {12, 12}, {12, 12}}};
		s.shape = {{199, 39, 301, 111}, {{8, 8}, {8, 8}, {8, 8}, {8, 8}}};
		s.sigma = 4;
		s.c = draw::color::rgb(0x2040c0, 0.8f);
		s.inset = true;
		return s;
	}

	bool inside(const draw::rounded_box& b, float x, float y)
	{
		if(x < b.r.left || x > b.r.right || y < b.r.top || y > b.r.bottom) return false;

		const bool left = x < (b.r.left + b.r.right) / 2;
		const bool top = y < (b.r.top + b.r.bottom) / 2;
		const draw::size r = b.radii[top ? (left ? 0 : 1) : (left ? 3 : 2)];
		if(r.width <= 0 || r.height <= 0) return true;

		const float cx = left ? b.r.left + r.width : b.r.right - r.width;
		const float cy = top ? b.r.top + r.height : b.r.bottom - r.height;
		if((left ? x >= cx : x <= cx) || (top ? y >= cy : y <= cy)) return true;

		const float u = (x - cx) / r.width;
		const float v = (y - cy) / r.height;
		return u * u + v * v <= 1;
	}

	std::vector<float> gaussian(float sigma)
	{
		const int radius = static_cast<int>(std::ceil(sigma * 4));
		std::vector<float> kernel(radius * 2 + 1);

		float total = 0;
		for(int k = -radius; k <= radius; ++k)
		{
			kernel[k + radius] = std::exp(-k * k / (2 * sigma * sigma));
			total += kernel[k + radius];
		}

		for(float& k : kernel)
			k /= total;

		return kernel;
	}

	// a shadow worked out the slow way: the shape at a quarter pixel, blurred by a sampled gaussian
	void reference_shadow(const draw::box_shadow& s, std::vector<float>& rgb)
	{
		constexpr int q = 4;
		const int w = k_width * q;
		const int h = k_height * q;

		std::vector<float> mask(size_t(w) * h);
		for(int y = 0; y < h; ++y)
			for(int x = 0; x < w; ++x)
				mask[size_t(y) * w + x] = inside(s.shape, (x + 0.5f) / q, (y + 0.5f) / q) ? 1.0f : 0.0f;

		const std::vector<float> kernel = gaussian(s.sigma * q);
		const int radius = static_cast<int>(kernel.size() / 2);

		std::vector<float> across(mask.size());
		for(int y = 0; y < h; ++y)
		{
			for(int x = 0; x < w; ++x)
			{
				float sum = 0;
				for(int k = -radius; k <= radius; ++k)
					if(x + k >= 0 && x + k < w) sum += kernel[k + radius] * mask[size_t(y) * w + x + k];

				across[size_t(y) * w + x] = sum;
			}
		}

		const auto down = [&](int x, int y)
		{
			float sum = 0;
			for(int k = -radius; k <= radius; ++k)
				if(y + k >= 0 && y + k < h) sum += kernel[k + radius] * across[size_t(y + k) * w + x];

			return sum;
		};

		for(uint32_t py = 0; py < k_height; ++py)
		{
			for(uint32_t px = 0; px < k_width; ++px)
			{
				// the pixel's centre lies between four samples
				const int x = static_cast<int>(px) * q + q / 2 - 1;
				const int y = static_cast<int>(py) * q + q / 2 - 1;
				const float v = (down(x, y) + down(x + 1, y) + down(x, y + 1) + down(x + 1, y + 1)) / 4;

				constexpr int n = 16;
				float in_box = 0;
				for(int sy = 0; sy < n; ++sy)
					for(int sx = 0; sx < n; ++sx)
						if(inside(s.box, px + (sx + 0.5f) / n, py + (sy + 0.5f) / n)) in_box += 1.0f / (n * n);

				const float a = s.c.a * (s.inset ? (1 - v) * in_box : v * (1 - in_box));

				float* out = &rgb[(size_t(py) * k_width + px) * 3];
				out[0] = out[0] * (1 - a) + s.c.r * a;
				out[1] = out[1] * (1 - a) + s.c.g * a;
				out[2] = out[2] * (1 - a) + s.c.b * a;
			}
		}
	}

	void shadows(draw::context& c)
	{
		c.clear(draw::color::rgb(0xffffff));
		c.draw_box_shadow(outer_shadow());
		c.draw_box_shadow(inset_shadow());
	}

	// under a clip and transforms that keep the blur round, stretch it and turn it
	void turned_shadows(draw::context& c)
	{
		c.clear(draw::color::rgb(0xffffff));
		c.push_clip({10, 10, 290, 190});

		c.set_transform(draw::matrix::scale(0.5f, 0.5f) * draw::matrix::translation(4.3f, 2.6f));
		c.draw_box_shadow(outer_shadow());
		c.set_transform(draw::matrix::scale(0.8f, 0.5f) * draw::matrix::translation(80, 0));
		c.draw_box_shadow(outer_shadow());
		c.set_transform(draw::matrix::rotation(20, {100, 70}) * draw::matrix::scale(0.6f, 0.6f) * draw::matrix::translation(20, 100));
		c.draw_box_shadow(outer_shadow());
		c.set_transform(draw::matrix::rotation(20, {245, 70}) * draw::matrix::scale(0.9f, 0.7f) * draw::matrix::translation(10, 70));
		c.draw_box_shadow(inset_shadow());

		c.set_transform({});
		c.pop_clip();
	}

	// the kept picture of a shadow: the same as when it was made, also for another context and after it was dropped
	void test_kept_shadows()
	{
		draw::device& d2d = draw::d2d::backend_device();
		const std::unique_ptr<draw::context> first = d2d.new_context();
		const std::unique_ptr<draw::context> second = d2d.new_context();
		if(!first || !second) return check(false, "draw d2d: context");

		d2d.drop_unused(0);
		const std::vector<uint8_t> made = render(*first, shadows);
		check(!made.empty() && made == render(*first, shadows), "draw d2d: a kept shadow is the same");
		check(made == render(*second, shadows), "draw d2d: a kept shadow of another context is the same");

		d2d.drop_unused(0);
		check(made == render(*second, shadows), "draw d2d: a shadow made again is the same");

		const auto recorded = [](draw::context& c)
		{
			const std::shared_ptr<draw::image> picture = c.record(shadows);
			return render(c,
			              [&](draw::context& to)
			              {
							  if(picture) to.draw_image(*picture);
						  });
		};
		check(made == recorded(*first), "draw d2d: shadows in a recording are the same");

		// a software target has a device of its own
		std::vector<uint32_t> pixels(size_t(k_width) * k_height);
		check(d2d.paint_pixels(pixels.data(), k_width, k_height, shadows), "draw d2d: shadows on a software target");

		const auto* soft = reinterpret_cast<const uint8_t*>(pixels.data());
		int worst = 0;
		for(size_t i = 0; i < made.size(); ++i)
			worst = std::max(worst, std::abs(int(made[i]) - int(soft[i])));

		std::printf("  draw d2d shadows, software target vs the GPU: max %d\n", worst);

		// the round corners are antialiased differently
		check(worst <= 24, "draw d2d: shadows on a software target match");
	}

	// bitmaps read right after they are drawn, without a flush(), in every way there is
	void reads(draw::context& c, const std::function<void(const char*, bool)>& result)
	{
		constexpr uint32_t k_size = 64;
		const draw::rect all = {0, 0, k_size, k_size};
		const auto color_of = [](uint32_t rgb)
		{
			return draw::paint::of(draw::color::rgb(rgb));
		};

		draw::bitmap_options target;
		target.target = true;
		draw::bitmap_options read;
		read.cpu_read = true;

		const draw::bitmap_ptr frame = c.create_bitmap(k_size, k_size, target);
		const draw::bitmap_ptr source = c.create_bitmap(k_size, k_size, target);
		const draw::bitmap_ptr copy = c.create_bitmap(k_size, k_size, target);
		const draw::bitmap_ptr back = c.create_bitmap(k_size, k_size, read);
		if(!frame || !source || !copy || !back) return result("bitmaps", false);

		const auto shows = [&](uint32_t rgb)
		{
			if(!back->copy_from(nullptr, *frame, nullptr)) return false;

			uint32_t pitch = 0;
			const uint8_t* p = back->map(pitch);
			if(!p) return false;

			uint32_t got = 0;
			std::memcpy(&got, p + (k_size / 2) * pitch + (k_size / 2) * 4, 4);
			back->unmap();
			return (got & 0xFFFFFF) == rgb;
		};

		const auto fill = [&](draw::bitmap& b, uint32_t rgb)
		{
			c.set_target(&b);
			c.clear(draw::color::rgb(0));
			c.fill_rect(all, color_of(rgb));
			c.set_target(frame.get());
		};

		c.set_target(frame.get());
		c.begin_draw();

		fill(*source, 0x102030);
		c.draw_bitmap(*source, all);
		result("a drawn bitmap drawn", shows(0x102030));

		fill(*source, 0x203040);
		const draw::effect_ptr fade = c.create_effect(draw::effect::kind::opacity);
		const draw::effect_ptr outer = c.create_effect(draw::effect::kind::opacity);
		fade->set_input(0, source.get());
		outer->set_input(0, fade.get());
		c.draw_image(*outer);
		result("through two effects", shows(0x203040));

		// the effect was made before the drawing
		fill(*source, 0x304050);
		c.draw_image(*outer);
		fill(*source, 0xFFFFFF);
		result("drawn over after it was read by an effect", shows(0x304050));

		fill(*source, 0x405060);
		copy->copy_from(nullptr, *source, nullptr);
		c.draw_bitmap(*copy, all);
		result("copied", shows(0x405060));

		const std::vector<uint32_t> white(k_size * k_size, 0xFFFFFFFF);
		c.draw_bitmap(*copy, all);
		copy->write(0, 0, k_size, k_size, white.data(), k_size * 4);
		result("written over after it was drawn", shows(0x405060));

		c.fill_rect(all, color_of(0x506070));
		copy->copy_from(nullptr, *frame, nullptr);
		c.clear(draw::color::rgb(0));
		c.draw_bitmap(*copy, all);
		result("the target copied", shows(0x506070));

		fill(*source, 0x607080);
		const draw::bitmap_ptr drawn = c.create_drawn_bitmap(k_size, k_size, [&](draw::context& to) { to.draw_bitmap(*source, all); });
		if(drawn) c.draw_bitmap(*drawn, all);
		result("read by another context", drawn && shows(0x607080));

		fill(*source, 0x708090);
		draw::paint pattern;
		pattern.kind = draw::paint::pattern;
		pattern.pattern_bitmap = source;
		c.fill_rect(all, pattern);
		result("as a pattern", shows(0x708090));

		const bool ended = c.end_draw();
		c.set_target(nullptr);
		result("ended", ended);
	}

	void test_reads(const char* backend, draw::context& c)
	{
		reads(c, [&](const char* what, bool ok) { check(ok, (std::string("draw ") + backend + " without a flush: " + what).c_str()); });
	}

	void test_shadows(const char* backend, draw::context& c, double max_mean, int max_worst)
	{
		const std::vector<uint8_t> got = render(c, shadows);
		if(got.empty()) return check(false, (std::string("draw ") + backend + " shadows: drawn").c_str());

		std::vector<float> want(size_t(k_width) * k_height * 3, 1.0f);
		reference_shadow(outer_shadow(), want);
		reference_shadow(inset_shadow(), want);

		int worst = 0;
		double sum = 0;
		for(size_t p = 0; p < size_t(k_width) * k_height; ++p)
		{
			for(int ch = 0; ch < 3; ++ch)
			{
				const int a = got[p * 4 + 2 - ch];
				const int b = static_cast<int>(std::lround(want[p * 3 + ch] * 255));
				sum += std::abs(a - b);
				worst = std::max(worst, std::abs(a - b));
			}
		}

		const double mean = sum / (double(k_width) * k_height * 3);
		std::printf("  draw %s shadows vs a sampled gaussian: mean %.3f, max %d\n", backend, mean, worst);

		check(mean < max_mean && worst <= max_worst, (std::string("draw ") + backend + " shadows match a sampled gaussian").c_str());
	}

	// even-odd or nonzero, by the crossings of a ray to the right
	bool polygon_inside(const std::vector<draw::point>& v, float x, float y, draw::fill_rule rule)
	{
		int winding = 0;
		for(size_t i = 0; i < v.size(); ++i)
		{
			const draw::point a = v[i];
			const draw::point b = v[(i + 1) % v.size()];
			if((a.y <= y) == (b.y <= y)) continue;

			const float cx = a.x + (y - a.y) * (b.x - a.x) / (b.y - a.y);
			if(cx > x) winding += b.y > a.y ? 1 : -1;
		}

		return rule == draw::fill_rule::nonzero ? winding != 0 : (winding & 1) != 0;
	}

	// the rasterizer's coverage against 64 x 64 samples a pixel
	int raster_error(const std::vector<draw::point>& v, draw::fill_rule rule)
	{
		std::vector<draw::raster::line> lines;
		for(size_t i = 0; i < v.size(); ++i)
		{
			const draw::point a = v[i];
			const draw::point b = v[(i + 1) % v.size()];
			lines.push_back({a.x, a.y, b.x, b.y});
		}

		constexpr int w = 48;
		constexpr int h = 40;
		draw::raster::coverage cover;
		draw::raster::fill(lines, rule, {0, 0, w, h}, cover);

		std::vector<int> got(w * h, 0);
		for(const draw::raster::span& sp : cover.spans)
			for(int y = sp.top; y < sp.bottom; ++y)
				for(int x = sp.left; x < sp.right; ++x)
					got[y * w + x] = 255;

		for(const draw::raster::strip& st : cover.strips)
		{
			for(int r = 0; r < draw::raster::k_rows; ++r)
			{
				for(int c = 0; c < st.w; ++c)
				{
					const int x = st.x + c;
					const int y = st.y + r;
					if(x >= 0 && x < w && y >= 0 && y < h) got[y * w + x] = cover.alpha[st.alpha + r * st.w + c];
				}
			}
		}

		constexpr int n = 64;
		int worst = 0;
		for(int y = 0; y < h; ++y)
		{
			for(int x = 0; x < w; ++x)
			{
				int inside = 0;
				for(int sy = 0; sy < n; ++sy)
					for(int sx = 0; sx < n; ++sx)
						if(polygon_inside(v, x + (sx + 0.5f) / n, y + (sy + 0.5f) / n, rule)) ++inside;

				const int want = (inside * 255 + n * n / 2) / (n * n);
				worst = std::max(worst, std::abs(want - got[y * w + x]));
			}
		}

		return worst;
	}

	void test_raster()
	{
		const std::vector<draw::point> box = {{3.25f, 2.75f}, {40.5f, 2.75f}, {40.5f, 30.4f}, {3.25f, 30.4f}};
		const std::vector<draw::point> triangle = {{2.3f, 37.1f}, {45.7f, 1.2f}, {30.2f, 38.9f}};
		const std::vector<draw::point> star = {{24, 1.5f}, {37.4f, 36.8f}, {3.1f, 14.2f}, {44.6f, 14.9f}, {10.3f, 37.2f}};
		// reaches past the area on every side
		const std::vector<draw::point> outside = {{-10, 5.5f}, {60, -3}, {52, 45.2f}, {8.6f, 50}};

		const int e1 = raster_error(box, draw::fill_rule::nonzero);
		const int e2 = raster_error(triangle, draw::fill_rule::nonzero);
		const int e3 = raster_error(star, draw::fill_rule::nonzero);
		const int e4 = raster_error(star, draw::fill_rule::even_odd);
		const int e5 = raster_error(outside, draw::fill_rule::even_odd);

		std::printf("  draw raster vs samples: box %d, triangle %d, star %d / %d, clipped %d\n", e1, e2, e3, e4, e5);
		check(std::max({e1, e2, e5}) <= 3, "draw raster coverage matches samples");
		// where edges cross inside a sub-row; Direct2D's coverage steps by 16
		check(std::max(e3, e4) <= 20, "draw raster coverage where edges cross");
	}

	// a recording drawn under a turn against the same drawing made directly; Direct2D can't record while it draws
	void recording(draw::context& c)
	{
		const draw::paint gold = draw::paint::of(draw::color::rgb(0xe0a020));
		const draw::matrix turn = draw::matrix::rotation(-15) * draw::matrix::translation(160, 120);

		const auto direct = [&](draw::context& r)
		{
			r.clear(draw::color::rgb(0xffffff));
			r.set_transform(turn);
			r.fill_path(star(0, 0, 60), gold);
			r.set_transform({});
		};

		const auto replayed = [&](draw::context& r)
		{
			r.clear(draw::color::rgb(0xffffff));
			const auto drawn = r.record([&](draw::context& in) { in.fill_path(star(0, 0, 60), gold); });
			r.set_transform(turn);
			if(drawn) r.draw_image(*drawn, nullptr, nullptr, draw::interpolation::linear, draw::composite::source_over);
			r.set_transform({});
		};

		const std::vector<uint8_t> a = render(c, direct);
		const std::vector<uint8_t> b = render(c, replayed);
		if(a.empty() || a.size() != b.size()) return check(false, "draw gpu: recording renders");

		double sum = 0;
		for(size_t i = 0; i < a.size(); ++i)
			sum += std::abs(int(a[i]) - int(b[i]));

		const double mean = sum / a.size();
		std::printf("  draw gpu recording vs direct: mean %.3f\n", mean);
		check(mean < 1.5, "draw gpu recording matches direct drawing");
	}

	// Direct3D 11 textures as bitmaps: what Direct3D 11 wrote last is read, what is drawn ends up in them
	void d3d11_bitmaps(draw::context& c, const char* name)
	{
		using Microsoft::WRL::ComPtr;
		const std::string prefix = std::string("draw ") + name + ": ";

		ComPtr<ID3D11Device> d3d = frame_device();
		ComPtr<ID3D11DeviceContext> ctx;
		d3d->GetImmediateContext(&ctx);

		D3D11_TEXTURE2D_DESC td{};
		td.Width = td.Height = 16;
		td.MipLevels = td.ArraySize = 1;
		td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
		td.SampleDesc.Count = 1;
		td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;

		for(UINT misc : {0u, UINT(D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_NTHANDLE)})
		{
			td.MiscFlags = misc;

			ComPtr<ID3D11Texture2D> from;
			ComPtr<ID3D11Texture2D> to;
			d3d->CreateTexture2D(&td, nullptr, &from);
			d3d->CreateTexture2D(&td, nullptr, &to);

			draw::bitmap_options target;
			target.target = true;
			target.overwritten = true;
			draw::bitmap_ptr source = c.create_bitmap(from.Get(), {});
			draw::bitmap_ptr out = c.create_bitmap(to.Get(), target);

			draw::bitmap_options read;
			read.cpu_read = true;
			draw::bitmap_ptr back = c.create_bitmap(16, 16, read, nullptr, 0);
			if(!source || !out || !back) return check(false, (prefix + "a bitmap of a Direct3D 11 texture").c_str());

			bool ok = true;
			for(uint32_t v : {0xff204060u, 0xff8090a0u})
			{
				std::vector<uint32_t> px(256, v);
				{
					draw::device_lock lock;
					ctx->UpdateSubresource(from.Get(), 0, nullptr, px.data(), 64, 0);
				}

				c.set_target(out.get());
				c.begin_draw();
				c.set_transform({});
				c.draw_bitmap(*source, {0, 0, 16, 16}, 1, draw::interpolation::nearest, nullptr);
				ok = c.end_draw() && ok;
				c.set_target(nullptr);

				// Direct3D 11's own reading of its texture
				draw::bitmap_ptr again = c.create_bitmap(to.Get(), {});
				back->copy_from(nullptr, *again, nullptr);

				uint32_t pitch = 0;
				const uint8_t* p = back->map(pitch);

				uint32_t got = 0;
				if(p) std::memcpy(&got, p + 5 * pitch + 20, 4);
				if(p) back->unmap();
				ok = ok && got == v;
			}

			check(ok, (prefix + (misc ? "a shared Direct3D 11 texture" : "a Direct3D 11 texture") + " in and out").c_str());
		}
	}

	// a window's frame: drawn, scrolled, presented with an overlay and after a resize
	void window_surfaces(gpu::api api, const char* name)
	{
		const std::string prefix = std::string("draw ") + name + ": ";
		auto w = window::create(window_options(), nullptr);
		if(!w) return;

		draw::device& dev = draw::gpu_backend::backend_device(api);
		std::unique_ptr<draw::window_surface> s = dev.create_window_surface(w->hwnd());

		const auto frame = [&]
		{
			RECT r{};
			GetClientRect(w->hwnd(), &r);
			if(!s->prepare(r.right, r.bottom)) return false;

			draw::context* c = s->begin_draw();
			if(!c) return false;

			c->clear(draw::color::rgb(0x336699));
			if(!s->end_draw()) return false;

			s->set_complete();
			return s->scroll(0, 5) && s->present();
		};

		check(frame(), (prefix + "a window's frame").c_str());

		bool overlay = false;
		s->set_overlay(
			[&](draw::context& c, const draw::bitmap_ptr& under)
			{
				overlay = under != nullptr;
				c.fill_rect({5, 5, 50, 50}, draw::paint::of(draw::color::rgb(0xff0000)));
			});

		w->set_size(400, 300);
		check(frame() && overlay, (prefix + "after a resize, with an overlay").c_str());
	}

	std::string file_text(const std::string& path)
	{
		std::ifstream in(path, std::ios::binary);
		std::stringstream s;
		s << in.rdbuf();
		return s.str();
	}

	// the SPIR-V in the sources was made from the shaders as they are now
	void spirv_is_current()
	{
		const std::string folder = YD_SHADER_SOURCES;
		for(const char* name : {"quad", "plain", "filter"})
		{
			uint32_t h = 2166136261u;
			for(char c : file_text(folder + "/" + name + ".hlsl"))
				if(c != '\r') h = (h ^ static_cast<uint8_t>(c)) * 16777619u;

			char hash[16];
			std::snprintf(hash, sizeof(hash), " %08x", h);

			for(const char* stage : {"vs", "ps"})
			{
				const std::string made = file_text(folder + "/spirv/" + name + "_" + stage + ".h");
				check(made.find(hash) != std::string::npos, "draw vulkan: SPIR-V is current (build yurba-display-spirv)");
			}
		}
	}

	uint32_t pixel_at(const std::vector<uint8_t>& px, uint32_t x, uint32_t y)
	{
		uint32_t v = 0;
		if(!px.empty()) std::memcpy(&v, px.data() + (size_t{y} * k_width + x) * 4, 4);
		return v;
	}

	// shapes, gradients, text, pictures and effect graphs far past what a page needs
	void test_extremes(const char* name, draw::context& c)
	{
		const std::string prefix = std::string("draw ") + name + ": ";
		const draw::paint red = draw::paint::of(draw::color::rgb(0xff0000));

		const std::vector<uint8_t> far_away = render(c,
		                                             [&](draw::context& r)
		                                             {
														 r.clear(draw::color::rgb(0xffffff));

														 draw::path tall;
														 tall.move_to({10, -1e38f});
														 tall.line_to({10, 1e38f});
														 tall.line_to({20, 0});
														 tall.close();
														 r.fill_path(tall, red);

														 // its top edge falls by less than a float can divide by
														 draw::path flat;
														 flat.move_to({50, 0});
														 flat.line_to({90, 1e-40f});
														 flat.line_to({90, 50});
														 flat.line_to({50, 50});
														 flat.close();
														 r.fill_path(flat, red);
													 });
		check(pixel_at(far_away, 15, 100) == 0xffff0000u && pixel_at(far_away, 25, 100) == 0xffffffffu,
		      (prefix + "a path with points far away").c_str());
		check(pixel_at(far_away, 70, 25) == 0xffff0000u && pixel_at(far_away, 100, 25) == 0xffffffffu,
		      (prefix + "a path with an edge almost level").c_str());

		// what is in view of a long turned run is what a short one shows
		std::wstring letters;
		for(int i = 0; i < 8000; ++i)
			letters += static_cast<wchar_t>(L'A' + i % 26);

		const auto turned = [&](size_t count)
		{
			const text t = shape_text(L"Arial", letters.substr(0, count).c_str(), 12);
			return render(c,
			              [&](draw::context& r)
			              {
							  r.clear(draw::color::rgb(0xffffff));
							  r.set_transform(draw::matrix::rotation(45));
							  if(t.face) draw_text(r, t, 12, {20, 0}, draw::color::rgb(0x000000));
							  r.set_transform({});
						  });
		};

		const std::vector<uint8_t> long_run = turned(letters.size());
		check(!long_run.empty() && long_run == turned(200), (prefix + "a long turned run").c_str());

		// taller than a filter pass was let to be
		const std::vector<uint32_t> blue(size_t{128} * 12000, 0xff0000ffu);
		const std::vector<uint8_t> shrunk =
			render(c,
		           [&](draw::context& r)
		           {
					   r.clear(draw::color::rgb(0xffffff));
					   const draw::bitmap_ptr b = r.create_bitmap(128, 12000, {}, blue.data(), 128 * 4);
					   if(b) r.draw_bitmap(*b, {0, 0, 64, 230}, 1, draw::interpolation::high_quality_cubic, nullptr);
				   });
		check(pixel_at(shrunk, 32, 115) == 0xff0000ffu, (prefix + "a tall picture made smaller").c_str());

		// each effect reads the one before it twice: 2^40 ways through the graph
		const ULONGLONG started = GetTickCount64();
		const std::vector<uint8_t> chained =
			render(c,
		           [&](draw::context& r)
		           {
					   r.clear(draw::color::rgb(0xffffff));
					   const std::vector<uint32_t> px(16 * 16, 0xff0000ffu);
					   const draw::bitmap_ptr b = r.create_bitmap(16, 16, {}, px.data(), 16 * 4);
					   if(!b) return;

					   std::vector<draw::effect_ptr> chain;
					   draw::image* last = b.get();
					   for(int i = 0; i < 40; ++i)
					   {
						   draw::effect_ptr e = r.create_effect(draw::effect::kind::blend);
						   if(!e) return;

						   e->set_blend(draw::blend_mode::darken);
						   e->set_input(0, last);
						   e->set_input(1, last);
						   last = e.get();
						   chain.push_back(std::move(e));
					   }

					   r.draw_image(*last, nullptr, nullptr, draw::interpolation::nearest, draw::composite::source_over);
				   });
		check(pixel_at(chained, 8, 8) == 0xff0000ffu && GetTickCount64() - started < 20000,
		      (prefix + "effects that read each other twice").c_str());
	}

	// the colours past where the gradient's position is a number
	void test_far_gradients(draw::context& c)
	{
		for(const draw::paint::kind_t kind : {draw::paint::linear, draw::paint::radial})
			for(const draw::extend spread : {draw::extend::clamp, draw::extend::wrap})
			{
				draw::paint p;
				p.kind = kind;
				p.spread = spread;
				p.end = {1, 0};
				p.rx = p.ry = 1;
				p.transform = draw::matrix::scale(1e-37f, 1);
				p.stops = {{0, draw::color::rgb(0xff0000)}, {1, draw::color::rgb(0x0000ff)}};

				const std::vector<uint8_t> px = render(c,
				                                       [&](draw::context& r)
				                                       {
														   r.clear(draw::color::rgb(0xffffff));
														   r.fill_rect({0, 0, 320, 240}, p);
													   });
				check(pixel_at(px, 300, 100) == 0xff0000ffu, "draw cpu: a gradient far from its stops");
			}
	}

	// a clip that cuts a pixel in half covers it by half, with a layer inside it too
	void test_clip_around_layer(draw::context& c)
	{
		const std::vector<uint8_t> px = render(c,
		                                       [&](draw::context& r)
		                                       {
												   r.clear(draw::color::rgb(0x000000));
												   r.push_clip({10.5f, 0, 100, 100});
												   r.push_layer({});
												   r.fill_rect({0, 0, 320, 240}, draw::paint::of(draw::color::rgb(0xffffff)));
												   r.pop_layer();
												   r.pop_clip();
											   });
		const int half = static_cast<int>(pixel_at(px, 10, 50) & 0xff);
		check(std::abs(half - 0x80) <= 2 && pixel_at(px, 9, 50) == 0xff000000u && pixel_at(px, 11, 50) == 0xffffffffu,
		      "draw cpu: a clip around a layer");
	}

	void gpu_draws(gpu::api api, const char* name)
	{
		std::unique_ptr<draw::context> c = draw::gpu_backend::backend_device(api).new_context();
		if(!c) return check(false, "draw gpu: context");

		check(draw::gpu_backend::api_in_use(api) == api, (std::string("draw ") + name + ": runs on its API").c_str());
		compare(name, *c, "shapes", shapes, 0.15, 80);
		compare(name, *c, "text", texts, 0.05, 0);
		compare(name, *c, "more text", more_texts, 0.1, 20);
		compare(name, *c, "spaced text", spaced_texts, 0.1, 0);
		compare(name, *c, "patterns", patterns, 0.2, 100);
		compare(name, *c, "composites", composites, 0.1, 0);
		compare(name, *c, "mesh", mesh, 1.5, 50);
		compare(name, *c, "many stops", many_stops, 1, 0);
		compare(name, *c, "large blurs", large_blurs, 2.5, 0);
		compare(name, *c, "scaled images", scaled_images, 0.2, 100);
		compare(name, *c, "standalone", standalone, 0.15, 20);
		recording(*c);
		// Direct2D steps its edge coverage by 1/16, the strips have the exact area
		compare(name, *c, "paths", paths, 0.3, 800);
		compare(name, *c, "layers", layers, 0.3, 800);
		compare(name, *c, "effects", effects, 0.2, 0);
		compare(name, *c, "filter effects", filter_effects, 0.3, 40);
		test_shadows(name, *c, 0.1, 8);
		test_reads(name, *c);
		compare(name, *c, "turned shadows", turned_shadows, 0.3, 100);
		test_extremes(name, *c);
		d3d11_bitmaps(*c, name);
		window_surfaces(api, name);
	}

	// a mask's alpha times each channel, in fours and one at a time
	void test_software_mask()
	{
		constexpr uint32_t k_size = 7;
		constexpr uint32_t k_source = 0xFFFF8040;
		const std::vector<uint32_t> source(k_size * k_size, k_source);
		std::vector<uint32_t> mask(k_size * k_size, 0xFFFFFFFF);
		mask[1] = 0x80808080;
		mask[5] = 0;

		std::vector<uint32_t> pixels(k_size * k_size, 0);
		const auto paint = [&](draw::context& c)
		{
			draw::effect_ptr masked = c.create_effect(draw::effect::kind::alpha_mask);
			const draw::bitmap_ptr from = c.create_bitmap(k_size, k_size, {}, source.data());
			const draw::bitmap_ptr by = c.create_bitmap(k_size, k_size, {}, mask.data());

			masked->set_input(0, from.get());
			masked->set_input(1, by.get());
			c.draw_image(*masked, nullptr, nullptr, draw::interpolation::nearest, draw::composite::source_over);
		};

		check(draw::device::software_device().paint_pixels(pixels.data(), k_size, k_size, paint), "draw cpu mask: drawn");
		check(pixels[0] == k_source && pixels[6] == k_source && pixels.back() == k_source, "draw cpu mask: opaque stays");
		check(pixels[1] == 0x80804020 && pixels[5] == 0, "draw cpu mask: half and none");
	}
} // namespace

void test_draw()
{
	spirv_is_current();
	gpu_draws(gpu::api::d3d11, "gpu");
	gpu_draws(gpu::api::d3d12, "dx12");
	gpu_draws(gpu::api::vulkan, "vulkan");

	std::unique_ptr<draw::context> cpu = draw::cpu::new_context();
	compare("cpu", *cpu, "shapes", shapes, 0.3, 800);
	compare("cpu", *cpu, "text", texts, 0.1, 50);
	compare("cpu", *cpu, "more text", more_texts, 0.1, 20);
	compare("cpu", *cpu, "spaced text", spaced_texts, 0.1, 0);
	compare("cpu", *cpu, "standalone", standalone, 0.15, 20);
	compare("cpu", *cpu, "patterns", patterns, 0.2, 100);
	compare("cpu", *cpu, "composites", composites, 0.1, 0);
	compare("cpu", *cpu, "mesh", mesh, 1.5, 50);
	compare("cpu", *cpu, "many stops", many_stops, 1, 0);
	compare("cpu", *cpu, "large blurs", large_blurs, 2.5, 0);
	compare("cpu", *cpu, "scaled images", scaled_images, 0.2, 100);
	compare("cpu", *cpu, "paths", paths, 0.3, 800);
	compare("cpu", *cpu, "layers", layers, 0.3, 800);
	compare("cpu", *cpu, "effects", effects, 0.2, 0);
	compare("cpu", *cpu, "filter effects", filter_effects, 0.3, 40);
	test_shadows("cpu", *cpu, 0.1, 8);
	test_reads("cpu", *cpu);
	compare("cpu", *cpu, "turned shadows", turned_shadows, 0.3, 100);
	test_extremes("cpu", *cpu);
	test_far_gradients(*cpu);
	test_clip_around_layer(*cpu);

	// Direct2D antialiases the box's round corners in coarser steps
	if(const std::unique_ptr<draw::context> d2d = draw::d2d::backend_device().new_context())
	{
		test_shadows("d2d", *d2d, 0.15, 24);
		test_reads("d2d", *d2d);
	}

	test_kept_shadows();
	test_software_mask();
	test_raster();
}
