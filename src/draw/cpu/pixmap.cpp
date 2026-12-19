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
					rgba lerp(const rgba& a, const rgba& b, float t)
					{
						return {a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t, a.a + (b.a - a.a) * t};
					}

					rgba scaled(const rgba& c, float k)
					{
						return {c.r * k, c.g * k, c.b * k, c.a * k};
					}

					float spread_t(float t, extend spread)
					{
						if(spread == extend::wrap) return t - std::floor(t);

						if(spread == extend::mirror)
						{
							const float half = t * 0.5f - std::floor(t * 0.5f);
							return 1 - std::abs(half * 2 - 1);
						}

						return std::clamp(t, 0.0f, 1.0f);
					}

					int extended(int v, int size, extend e)
					{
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

				pixmap::pixmap(uint32_t width, uint32_t height, alpha mode)
					: m_width(width), m_height(height), m_mode(mode), m_pixels(size_t(width) * height, 0)
				{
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
					return reinterpret_cast<const uint8_t*>(m_pixels.data());
				}

				rgba pixmap::texel(int x, int y) const
				{
					rgba c = unpack(row(y)[x]);
					if(m_mode == alpha::ignore) c.a = 1;
					if(m_mode == alpha::straight) c = {c.r * c.a, c.g * c.a, c.b * c.a, c.a};
					return c;
				}

				rgba pixmap::sample(float x, float y, interpolation filter, extend ex, extend ey) const
				{
					const int w = static_cast<int>(m_width);
					const int h = static_cast<int>(m_height);
					if(!w || !h) return {};

					if(filter == interpolation::nearest)
					{
						const int ix = static_cast<int>(std::floor(x));
						const int iy = static_cast<int>(std::floor(y));
						return texel(extended(ix, w, ex), extended(iy, h, ey));
					}

					const float fx = x - 0.5f;
					const float fy = y - 0.5f;
					const int x0 = static_cast<int>(std::floor(fx));
					const int y0 = static_cast<int>(std::floor(fy));
					const float tx = fx - x0;
					const float ty = fy - y0;

					const rgba top =
						lerp(texel(extended(x0, w, ex), extended(y0, h, ey)), texel(extended(x0 + 1, w, ex), extended(y0, h, ey)), tx);
					const rgba bottom = lerp(texel(extended(x0, w, ex), extended(y0 + 1, h, ey)),
					                         texel(extended(x0 + 1, w, ex), extended(y0 + 1, h, ey)), tx);
					return lerp(top, bottom, ty);
				}

				shader::shader(const paint& p, const matrix& to_paint) : m_kind(p.kind), m_to_paint(to_paint), m_paint(&p)
				{
					m_color = premultiplied(p.c, p.opacity);

					if(p.kind == paint::linear || p.kind == paint::radial)
					{
						m_stops = p.stops;
						std::stable_sort(m_stops.begin(), m_stops.end(),
						                 [](const gradient_stop& a, const gradient_stop& b) { return a.offset < b.offset; });
					}

					if(p.kind == paint::pattern) m_pattern = std::dynamic_pointer_cast<pixmap>(p.pattern_bitmap);
				}

				// interpolated premultiplied in sRGB, as CSS and Chrome do
				rgba shader::gradient(float t) const
				{
					if(m_stops.empty()) return {};

					rgba prev = premultiplied(m_stops[0].c, 1);
					float at = m_stops[0].offset;
					if(t <= at) return prev;

					for(size_t k = 1; k < m_stops.size(); ++k)
					{
						const rgba next = premultiplied(m_stops[k].c, 1);
						const float next_at = m_stops[k].offset;
						if(t <= next_at) return lerp(prev, next, next_at > at ? (t - at) / (next_at - at) : 1);

						prev = next;
						at = next_at;
					}

					return prev;
				}

				void shader::row(int x, int y, int n, rgba* out) const
				{
					if(m_kind == paint::solid)
					{
						std::fill(out, out + n, m_color);
						return;
					}

					const paint& p = *m_paint;
					const matrix& m = m_to_paint;
					for(int i = 0; i < n; ++i)
					{
						const point b = m.apply({x + i + 0.5f, y + 0.5f});

						if(m_kind == paint::pattern)
						{
							out[i] = m_pattern ? scaled(m_pattern->sample(b.x, b.y, p.filter, p.extend_x, p.extend_y), p.opacity) : rgba{};
							continue;
						}

						float t = 0;
						if(m_kind == paint::linear)
						{
							const float dx = p.end.x - p.start.x;
							const float dy = p.end.y - p.start.y;
							const float len = dx * dx + dy * dy;
							t = len > 1e-12f ? ((b.x - p.start.x) * dx + (b.y - p.start.y) * dy) / len : 0;
						}
						else
						{
							// the circle through b of the family centred on origin * (1 - t) with radius t
							const float rx = std::max(p.rx, 1e-6f);
							const float ry = std::max(p.ry, 1e-6f);
							const float qx = (b.x - p.center.x) / rx;
							const float qy = (b.y - p.center.y) / ry;
							const float ox = p.origin_offset.x / rx;
							const float oy = p.origin_offset.y / ry;
							const float wx = qx - ox;
							const float wy = qy - oy;

							const float a = ox * ox + oy * oy - 1;
							const float bq = 2 * (wx * ox + wy * oy);
							const float cq = wx * wx + wy * wy;
							if(std::abs(a) < 1e-6f)
								t = bq != 0 ? -cq / bq : 0;
							else
								t = (-bq - std::sqrt(std::max(bq * bq - 4 * a * cq, 0.0f))) / (2 * a);
						}

						out[i] = scaled(gradient(spread_t(t, p.spread)), p.opacity);
					}
				}

				void blend_row(uint32_t* dst, int n, const rgba* src, const float* cover, primitive_blend mode)
				{
					for(int i = 0; i < n; ++i)
					{
						const float c = cover[i];
						if(c <= 0) continue;

						const rgba s = src[i];
						const rgba d = unpack(dst[i]);
						rgba out;
						switch(mode)
						{
						case primitive_blend::copy:
							out = lerp(d, s, c);
							break;
						case primitive_blend::add:
							out = {d.r + s.r * c, d.g + s.g * c, d.b + s.b * c, d.a + s.a * c};
							break;
						case primitive_blend::min:
							out = lerp(d, {std::min(s.r, d.r), std::min(s.g, d.g), std::min(s.b, d.b), std::min(s.a, d.a)}, c);
							break;
						case primitive_blend::max:
							out = lerp(d, {std::max(s.r, d.r), std::max(s.g, d.g), std::max(s.b, d.b), std::max(s.a, d.a)}, c);
							break;
						default:
						{
							const float k = 1 - s.a * c;
							out = {s.r * c + d.r * k, s.g * c + d.g * k, s.b * c + d.b * k, s.a * c + d.a * k};
							break;
						}
						}

						dst[i] = pack(out);
					}
				}

				void composite_row(uint32_t* dst, int n, const rgba* src, composite mode)
				{
					for(int i = 0; i < n; ++i)
					{
						const rgba s = src[i];
						const rgba d = unpack(dst[i]);

						// Porter-Duff: out = s * fa + d * fb
						float fa = 1;
						float fb = 1 - s.a;
						switch(mode)
						{
						case composite::destination_over:
							fa = 1 - d.a;
							fb = 1;
							break;
						case composite::source_in:
							fa = d.a;
							fb = 0;
							break;
						case composite::destination_in:
							fa = 0;
							fb = s.a;
							break;
						case composite::source_out:
							fa = 1 - d.a;
							fb = 0;
							break;
						case composite::destination_out:
							fa = 0;
							fb = 1 - s.a;
							break;
						case composite::source_atop:
							fa = d.a;
							fb = 1 - s.a;
							break;
						case composite::destination_atop:
							fa = 1 - d.a;
							fb = s.a;
							break;
						case composite::xor_:
							fa = 1 - d.a;
							fb = 1 - s.a;
							break;
						case composite::plus:
							fa = 1;
							fb = 1;
							break;
						case composite::source_copy:
						case composite::bounded_source_copy:
							fa = 1;
							fb = 0;
							break;
						case composite::mask_invert:
						{
							// the destination's colour inverted, times the source's colour, where the source covers it
							const float keep = 1 - s.a;
							const rgba out = {d.r * keep + (d.a - d.r) * s.r, d.g * keep + (d.a - d.g) * s.g,
							                  d.b * keep + (d.a - d.b) * s.b, d.a};
							dst[i] = pack(out);
							continue;
						}
						default:
							break;
						}

						dst[i] = pack({s.r * fa + d.r * fb, s.g * fa + d.g * fb, s.b * fa + d.b * fb, s.a * fa + d.a * fb});
					}
				}
			} // namespace cpu
		} // namespace draw
	} // namespace display
} // namespace yurba
