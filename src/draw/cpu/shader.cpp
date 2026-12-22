#include "cpu.h"

#include <algorithm>
#include <cfloat>
#include <cmath>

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
					__m128 loaded(const rgba& c)
					{
						return _mm_loadu_ps(&c.r);
					}

					// a clamped t stays: the first and last stretches go on
					float spread_t(float t, extend spread)
					{
						if(spread == extend::wrap) return t - std::floor(t);

						if(spread == extend::mirror)
						{
							const float half = t * 0.5f - std::floor(t * 0.5f);
							return 1 - std::abs(half * 2 - 1);
						}

						return t;
					}

					// a place too far to have a number takes the last stretch's colour
					float finite_t(float t)
					{
						return std::max(-FLT_MAX, std::min(FLT_MAX, t));
					}
				} // namespace

				shader::shader(const paint& p, const matrix& to_paint) : m_kind(p.kind), m_to_paint(to_paint), m_opacity(p.opacity)
				{
					if(p.kind == paint::solid) m_color = premultiplied(p.c, p.opacity);

					if(p.kind == paint::linear)
					{
						const float dx = p.end.x - p.start.x;
						const float dy = p.end.y - p.start.y;
						const float length = dx * dx + dy * dy;

						m_start = p.start;
						if(length > 1e-12f) m_axis = {dx / length, dy / length};
					}

					if(p.kind == paint::radial)
					{
						m_radii = {std::max(p.rx, 1e-6f), std::max(p.ry, 1e-6f)};
						m_center = p.center;
						m_focus = {p.origin_offset.x / m_radii.x, p.origin_offset.y / m_radii.y};
					}

					if(p.kind == paint::linear || p.kind == paint::radial)
					{
						m_spread = p.spread;
						add_stretches(p.stops);
					}

					if(p.kind == paint::pattern)
					{
						m_pattern = dynamic_cast<const pixmap*>(p.pattern_bitmap.get());
						m_filter = p.filter;
						m_extend_x = p.extend_x;
						m_extend_y = p.extend_y;
					}
				}

				shader::shader(const pixmap& px, const matrix& to_pixels, interpolation filter, float opacity)
					: m_kind(paint::pattern), m_to_paint(to_pixels), m_opacity(opacity), m_pattern(&px), m_filter(filter)
				{
				}

				// interpolated premultiplied in sRGB, as CSS and Chrome do
				void shader::add_stretches(const std::vector<gradient_stop>& stops)
				{
					std::vector<gradient_stop> sorted = stops;
					std::stable_sort(sorted.begin(), sorted.end(),
					                 [](const gradient_stop& a, const gradient_stop& b) { return a.offset < b.offset; });

					__m128 before = _mm_setzero_ps();
					float from = 0;
					for(const gradient_stop& stop : sorted)
					{
						const __m128 color = loaded(premultiplied(stop.c, m_opacity));
						const bool first = m_stretches.empty();
						const float length = first ? 0 : stop.offset - from;
						const __m128 step = length > 0 ? _mm_div_ps(_mm_sub_ps(color, before), _mm_set1_ps(length)) : _mm_setzero_ps();
						const __m128 base = length > 0 ? _mm_sub_ps(before, _mm_mul_ps(step, _mm_set1_ps(from))) : color;
						m_stretches.push_back({stop.offset, base, step});

						before = color;
						from = stop.offset;
					}

					m_stretches.push_back({FLT_MAX, before, _mm_setzero_ps()});
				}

				void shader::row(int x, int y, int n, rgba* out) const
				{
					if(m_kind == paint::solid)
						std::fill(out, out + n, m_color);
					else if(m_kind == paint::pattern)
						pattern_row(x, y, n, out);
					else
						gradient_row(x, y, n, out);
				}

				// t grows by step from pixel to pixel: each stretch is done in one go
				void shader::line_row(float t, float step, int n, rgba* out) const
				{
					step = finite_t(step);

					int i = 0;
					while(i < n)
					{
						const float at = finite_t(t + i * step);
						size_t k = 0;
						while(at > m_stretches[k].end)
							++k;

						// the first pixel past the stretch
						const float side = step > 0 ? m_stretches[k].end : k > 0 ? m_stretches[k - 1].end : -FLT_MAX;
						const float count = step != 0 ? (side - at) / step : FLT_MAX;
						const int end = count < n - i ? i + std::max(static_cast<int>(count), 0) + 1 : n;

						const stretch& s = m_stretches[k];
						const __m128 first = _mm_add_ps(s.base, _mm_mul_ps(s.step, _mm_set1_ps(at)));
						const __m128 pixel_step = _mm_mul_ps(s.step, _mm_set1_ps(step));

						const int from = i;
						for(; i < end; ++i)
							_mm_storeu_ps(&out[i].r, _mm_add_ps(first, _mm_mul_ps(pixel_step, _mm_set1_ps(static_cast<float>(i - from)))));
					}
				}

				void shader::gradient_row(int x, int y, int n, rgba* out) const
				{
					const point at = m_to_paint.apply({x + 0.5f, y + 0.5f});
					const bool linear = m_kind == paint::linear;

					// t of a line; for circles the place in radii from the focus
					const float line = (at.x - m_start.x) * m_axis.x + (at.y - m_start.y) * m_axis.y;
					const float line_step = m_to_paint.m11 * m_axis.x + m_to_paint.m12 * m_axis.y;
					const point place =
						linear ? point{} : point{(at.x - m_center.x) / m_radii.x - m_focus.x, (at.y - m_center.y) / m_radii.y - m_focus.y};
					const point place_step = linear ? point{} : point{m_to_paint.m11 / m_radii.x, m_to_paint.m12 / m_radii.y};
					const float a = m_focus.x * m_focus.x + m_focus.y * m_focus.y - 1;

					const auto radial = [&](float wx, float wy)
					{
						const float b = 2 * (wx * m_focus.x + wy * m_focus.y);
						const float c = wx * wx + wy * wy;
						if(std::abs(a) < 1e-6f) return b != 0 ? -c / b : 0;

						return (-b - std::sqrt(std::max(b * b - 4 * a * c, 0.0f))) / (2 * a);
					};

					if(linear && m_spread == extend::clamp)
					{
						line_row(line, line_step, n, out);
						return;
					}

					size_t k = 0;
					for(int i = 0; i < n; ++i)
					{
						const float place_t =
							linear ? line + i * line_step : radial(place.x + i * place_step.x, place.y + i * place_step.y);
						const float t = finite_t(spread_t(place_t, m_spread));

						if(k > 0 && t <= m_stretches[k - 1].end) k = 0;
						while(t > m_stretches[k].end)
							++k;

						const stretch& s = m_stretches[k];
						_mm_storeu_ps(&out[i].r, _mm_add_ps(s.base, _mm_mul_ps(s.step, _mm_set1_ps(t))));
					}
				}

				void shader::pattern_row(int x, int y, int n, rgba* out) const
				{
					if(!m_pattern)
					{
						std::fill_n(out, n, rgba{});
						return;
					}

					int dx = 0;
					int dy = 0;
					if(whole_move(m_to_paint, dx, dy))
					{
						m_pattern->tile_row(x + dx, y + dy, n, m_extend_x, m_extend_y, out);
					}
					else
					{
						const point first = m_to_paint.apply({x + 0.5f, y + 0.5f});
						for(int i = 0; i < n; ++i)
						{
							const float px = first.x + i * m_to_paint.m11;
							const float py = first.y + i * m_to_paint.m12;
							_mm_storeu_ps(&out[i].r, m_pattern->sample(px, py, m_filter, m_extend_x, m_extend_y));
						}
					}

					if(m_opacity == 1) return;

					const __m128 opacity = _mm_set1_ps(m_opacity);
					for(int i = 0; i < n; ++i)
						_mm_storeu_ps(&out[i].r, _mm_mul_ps(_mm_loadu_ps(&out[i].r), opacity));
				}
			} // namespace cpu
		} // namespace draw
	} // namespace display
} // namespace yurba
