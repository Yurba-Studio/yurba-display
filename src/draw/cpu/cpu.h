#pragma once

#include "../glyphs.h"
#include "../raster.h"
#include "simd.h"
#include <yurba/display/draw.h>

#include <dwrite_3.h>
#include <wrl/client.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <unordered_map>
#include <vector>

namespace yurba
{
	namespace display
	{
		namespace draw
		{
			// Draws in memory with the strip rasterizer: no GPU, no Direct2D. Pixels are premultiplied BGRA, 8 bits a channel.
			namespace cpu
			{
				struct rgba
				{
						float r = 0;
						float g = 0;
						float b = 0;
						float a = 0;
				};

				class pixmap : public bitmap, public std::enable_shared_from_this<pixmap>
				{
					public:
						// transparent
						pixmap(uint32_t width, uint32_t height, alpha mode);
						// premultiplied pixels of someone who keeps them
						pixmap(uint32_t* pixels, uint32_t width, uint32_t height);
						// a copy has pixels of its own
						pixmap(const pixmap& from);
						pixmap& operator=(const pixmap&) = delete;
						// the pixels of one of the same size and mode
						void copy_pixels(const pixmap& from);

						uint32_t width() const override { return m_width; }

						uint32_t height() const override { return m_height; }

						alpha alpha_mode() const override { return m_mode; }

						bool copy_from(const point* at, bitmap& from, const rect* source) override;
						bool write(uint32_t x, uint32_t y, uint32_t width, uint32_t height, const void* pixels, uint32_t pitch) override;
						const uint8_t* map(uint32_t& pitch) override;

						void unmap() override {}

						uint32_t* row(uint32_t y) { return m_pixels + size_t(y) * m_width; }

						const uint32_t* row(uint32_t y) const { return m_pixels + size_t(y) * m_width; }

						// premultiplied, whatever the bitmap's alpha mode
						__m128 texel(int x, int y) const;
						__m128 sample(float x, float y, interpolation filter, extend ex, extend ey) const;
						// n pixels of row y from x on, the picture repeated as told
						void tile_row(int x, int y, int n, extend ex, extend ey, rgba* out) const;
						// what to_pixels puts at n pixel centres of row y from x on, its edge pixels going on; 0 where cover is
						void sample_row(const matrix& to_pixels, int x, int y, int n, interpolation filter, const float* cover,
						                rgba* out) const;

					private:
						uint32_t m_width;
						uint32_t m_height;
						alpha m_mode;
						std::vector<uint32_t> m_own;
						uint32_t* m_pixels;
				};

				using pixmap_ptr = std::shared_ptr<pixmap>;

				// An image in pixels: an effect's output or a recording, its top left at x, y of its own space.
				struct raster_image
				{
						pixmap_ptr px;
						int x = 0;
						int y = 0;
				};

				// the image with premultiplied pixels
				raster_image plain(const raster_image& source);

				// the part of the destination area of px's s drawn to d with Catmull-Rom, as Direct2D's cubic; high quality
				// stretches the kernel when making smaller
				raster_image resampled(const pixmap& px, const rect& s, const rect& d, bool high_quality, const raster::area& area);

				// Images worked out when drawn: effects and recordings.
				class source_image
				{
					public:
						virtual ~source_image() = default;
						virtual raster_image evaluate() = 0;
				};

				// the image as pixels; empty for what this backend didn't make
				raster_image evaluate(image& i);
				// the image kept alive while an effect uses it, when this backend made it
				std::shared_ptr<image> keep(image* i);

				effect_ptr create_effect(effect::kind k);
				std::shared_ptr<image> recorded(raster_image r);

				inline uint32_t pack(const rgba& c)
				{
					return store(_mm_loadu_ps(&c.r));
				}

				inline rgba unpack(uint32_t p)
				{
					rgba out;
					_mm_storeu_ps(&out.r, load(p));
					return out;
				}

				inline rgba premultiplied(const color& c, float opacity)
				{
					const float a = c.a * opacity;
					return {c.r * a, c.g * a, c.b * a, a};
				}

				// true when m only moves by whole pixels, dx and dy
				bool whole_move(const matrix& m, int& dx, int& dy);

				// the paint's premultiplied colour at each of n pixel centres of row y from x on
				class shader
				{
					public:
						// to_paint takes device pixels to the space the paint is in
						shader(const paint& p, const matrix& to_paint);
						// a picture's pixels, its edge ones going on
						shader(const pixmap& px, const matrix& to_pixels, interpolation filter, float opacity);

						void row(int x, int y, int n, rgba* out) const;

						bool solid() const { return m_kind == paint::solid; }

						rgba color() const { return m_color; }

					private:
						// the gradient between two stops: its colour is base + step * t
						struct stretch
						{
								float end = 0;
								__m128 base;
								__m128 step;
						};

						void add_stretches(const std::vector<gradient_stop>& stops);
						void line_row(float t, float step, int n, rgba* out) const;
						void gradient_row(int x, int y, int n, rgba* out) const;
						void pattern_row(int x, int y, int n, rgba* out) const;

						paint::kind_t m_kind;
						rgba m_color;
						matrix m_to_paint;
						float m_opacity;

						std::vector<stretch> m_stretches;
						extend m_spread = extend::clamp;
						// t along a line: at 0, 0 and for a step along each axis
						point m_start;
						point m_axis;
						// the circle of the family centred on focus * (1 - t) with radius t, in radii from the centre
						point m_center;
						point m_radii;
						point m_focus;

						// kept alive by the paint
						const pixmap* m_pattern = nullptr;
						interpolation m_filter = interpolation::linear;
						extend m_extend_x = extend::clamp;
						extend m_extend_y = extend::clamp;
				};

				// the box blurred by a gaussian of sigma, at p
				float blurred_box(point p, const rounded_box& b, float sigma);
				// a pixel's coverage of the box; pixel is a device pixel's size in the box's space
				float box_cover(const rounded_box& b, point p, float pixel);

				// coverage in 0..1 blended over dst
				void blend_row(uint32_t* dst, int n, const rgba* src, const float* cover, primitive_blend mode);
				// over dst, with the coverage in bytes; null where all is covered
				void blend_solid(uint32_t* dst, int n, const rgba& color, const uint8_t* cover);
				void blend_over(uint32_t* dst, int n, const rgba* src, const uint8_t* cover);
				// premultiplied pixels over dst
				void blend_pixels(uint32_t* dst, int n, const uint32_t* src, const float* cover);
				void composite_row(uint32_t* dst, int n, const rgba* src, composite mode);

				// Glyph masks at the phases Direct2D places glyphs at.
				class glyph_cache
				{
					public:
						struct key
						{
								IDWriteFontFace* face = nullptr;
								float em = 0;
								float sx = 1;
								float sy = 1;
								uint16_t glyph = 0;
								uint8_t phase_x = 0;
								uint8_t phase_y = 0;
								text_antialias mode = text_antialias::grayscale;

								bool operator==(const key&) const = default;
						};

						// the mask with its offset from the glyph's whole pixel; null when DirectWrite can't make it
						const glyph_mask* get(const key& k);

					private:
						struct key_hash
						{
								size_t operator()(const key& k) const;
						};

						std::unordered_map<key, glyph_mask, key_hash> m_masks;
						// the faces of the keys, kept alive
						std::vector<Microsoft::WRL::ComPtr<IDWriteFontFace>> m_faces;
				};

				// origin is the target's top left in device pixels; ended runs after each end_draw()
				std::unique_ptr<context> new_context(point origin = {}, std::function<void()> ended = nullptr);
				std::shared_ptr<image> record(const std::function<void(context&)>& draw);
				device& backend_device();
			} // namespace cpu
		} // namespace draw
	} // namespace display
} // namespace yurba
