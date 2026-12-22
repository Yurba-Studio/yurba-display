#include "cpu.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace yurba
{
	namespace display
	{
		namespace draw
		{
			namespace cpu
			{
				namespace
				{
					__m128 lerp(__m128 a, __m128 b, __m128 t)
					{
						return _mm_add_ps(a, _mm_mul_ps(_mm_sub_ps(b, a), t));
					}

					int extended(int v, int size, extend e)
					{
						if(v >= 0 && v < size) return v;
						if(e == extend::clamp) return std::clamp(v, 0, size - 1);

						if(e == extend::wrap)
						{
							v %= size;
							return v < 0 ? v + size : v;
						}

						const int period = size * 2;
						v %= period;
						if(v < 0) v += period;
						return v < size ? v : period - 1 - v;
					}
				} // namespace

				bool whole_move(const matrix& m, int& dx, int& dy)
				{
					if(m.m11 != 1 || m.m12 != 0 || m.m21 != 0 || m.m22 != 1) return false;

					const float x = std::round(m.dx);
					const float y = std::round(m.dy);
					if(std::abs(m.dx - x) > 1e-3f || std::abs(m.dy - y) > 1e-3f) return false;

					dx = static_cast<int>(x);
					dy = static_cast<int>(y);
					return true;
				}

				pixmap::pixmap(uint32_t width, uint32_t height, alpha mode)
					: m_width(width), m_height(height), m_mode(mode), m_own(size_t(width) * height, 0), m_pixels(m_own.data())
				{
				}

				pixmap::pixmap(uint32_t* pixels, uint32_t width, uint32_t height)
					: m_width(width), m_height(height), m_mode(alpha::premultiplied), m_pixels(pixels)
				{
				}

				pixmap::pixmap(const pixmap& from) : pixmap(from.m_width, from.m_height, from.m_mode)
				{
					copy_pixels(from);
				}

				void pixmap::copy_pixels(const pixmap& from)
				{
					std::copy_n(from.m_pixels, size_t(m_width) * m_height, m_pixels);
				}

				bool pixmap::copy_from(const point* at, bitmap& from, const rect* source)
				{
					auto* other = dynamic_cast<pixmap*>(&from);
					if(!other) return false;

					const int sx = source ? static_cast<int>(source->left) : 0;
					const int sy = source ? static_cast<int>(source->top) : 0;
					const int sw = source ? static_cast<int>(source->width()) : static_cast<int>(other->width());
					const int sh = source ? static_cast<int>(source->height()) : static_cast<int>(other->height());
					const int dx = at ? static_cast<int>(at->x) : 0;
					const int dy = at ? static_cast<int>(at->y) : 0;

					for(int y = 0; y < sh; ++y)
					{
						const int fy = sy + y;
						const int ty = dy + y;
						if(fy < 0 || ty < 0 || fy >= static_cast<int>(other->height()) || ty >= static_cast<int>(m_height)) continue;

						for(int x = 0; x < sw; ++x)
						{
							const int fx = sx + x;
							const int tx = dx + x;
							if(fx < 0 || tx < 0 || fx >= static_cast<int>(other->width()) || tx >= static_cast<int>(m_width)) continue;

							row(ty)[tx] = other->row(fy)[fx];
						}
					}

					return true;
				}

				bool pixmap::write(uint32_t x, uint32_t y, uint32_t width, uint32_t height, const void* pixels, uint32_t pitch)
				{
					if(x + width > m_width || y + height > m_height) return false;

					const auto* from = static_cast<const uint8_t*>(pixels);
					for(uint32_t r = 0; r < height; ++r)
						std::memcpy(row(y + r) + x, from + size_t(r) * pitch, size_t(width) * 4);

					return true;
				}

				const uint8_t* pixmap::map(uint32_t& pitch)
				{
					pitch = m_width * 4;
					return reinterpret_cast<const uint8_t*>(m_pixels);
				}

				__m128 pixmap::texel(int x, int y) const
				{
					const __m128 c = load(row(y)[x]);
					if(m_mode == alpha::ignore) return with_alpha(c, 1);
					if(m_mode == alpha::straight) return with_alpha(_mm_mul_ps(c, alphas(c)), alpha_of(c));
					return c;
				}

				void pixmap::tile_row(int x, int y, int n, extend ex, extend ey, rgba* out) const
				{
					const int w = static_cast<int>(m_width);
					const int h = static_cast<int>(m_height);
					if(!w || !h)
					{
						std::fill_n(out, n, rgba{});
						return;
					}

					const int from = extended(y, h, ey);
					for(int i = 0; i < n; ++i)
						_mm_storeu_ps(&out[i].r, texel(extended(x + i, w, ex), from));
				}

				__m128 pixmap::sample(float x, float y, interpolation filter, extend ex, extend ey) const
				{
					const int w = static_cast<int>(m_width);
					const int h = static_cast<int>(m_height);
					if(!w || !h) return _mm_setzero_ps();

					if(filter == interpolation::nearest)
					{
						const int ix = whole_floor(x);
						const int iy = whole_floor(y);
						return texel(extended(ix, w, ex), extended(iy, h, ey));
					}

					const float fx = x - 0.5f;
					const float fy = y - 0.5f;
					const int x0 = whole_floor(fx);
					const int y0 = whole_floor(fy);
					const __m128 tx = _mm_set1_ps(fx - x0);
					const __m128 ty = _mm_set1_ps(fy - y0);

					const int left = extended(x0, w, ex);
					const int right = extended(x0 + 1, w, ex);
					const int above = extended(y0, h, ey);
					const int below = extended(y0 + 1, h, ey);

					const __m128 top = lerp(texel(left, above), texel(right, above), tx);
					const __m128 bottom = lerp(texel(left, below), texel(right, below), tx);
					return lerp(top, bottom, ty);
				}

				void pixmap::sample_row(const matrix& to_pixels, int x, int y, int n, interpolation filter, const float* cover,
				                        rgba* out) const
				{
					const int w = static_cast<int>(m_width);
					const int h = static_cast<int>(m_height);

					// each is one of the image's, whatever the filter
					int dx = 0;
					int dy = 0;
					if(w && h && whole_move(to_pixels, dx, dy))
					{
						const int row = std::clamp(y + dy, 0, h - 1);
						for(int i = 0; i < n; ++i)
							_mm_storeu_ps(&out[i].r, cover[i] > 0 ? texel(std::clamp(x + dx + i, 0, w - 1), row) : _mm_setzero_ps());

						return;
					}

					for(int i = 0; i < n; ++i)
					{
						out[i] = {};
						if(cover[i] <= 0) continue;

						const point p = to_pixels.apply({x + i + 0.5f, y + 0.5f});
						_mm_storeu_ps(&out[i].r, sample(p.x, p.y, filter, extend::clamp, extend::clamp));
					}
				}
			} // namespace cpu
		} // namespace draw
	} // namespace display
} // namespace yurba
