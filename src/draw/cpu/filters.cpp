#include "filters.h"

#include <algorithm>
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
					raster::area bounds_of(const raster_image& r)
					{
						if(!r.px) return {};

						return {r.x, r.y, r.x + static_cast<int>(r.px->width()), r.y + static_cast<int>(r.px->height())};
					}

					raster_image blank(const raster::area& a)
					{
						if(is_empty(a)) return {};

						const uint32_t w = static_cast<uint32_t>(a.right - a.left);
						const uint32_t h = static_cast<uint32_t>(a.bottom - a.top);
						return {std::make_shared<pixmap>(w, h, alpha::premultiplied), a.left, a.top};
					}

					// Rows of an image from x = left to right, clear outside of it.
					class row_reader
					{
						public:
							row_reader(const raster_image& image, int left, int right)
								: m_image(plain(image)),
								  m_bounds(bounds_of(m_image)),
								  m_left(left),
								  m_right(right),
								  m_copy(size_t(right - left))
							{
							}

							// good until the next call
							const uint32_t* row(int y)
							{
								const raster::area& b = m_bounds;
								const bool inside = y >= b.top && y < b.bottom;
								if(inside && m_left >= b.left && m_right <= b.right) return m_image.px->row(y - b.top) + (m_left - b.left);

								std::fill(m_copy.begin(), m_copy.end(), 0);

								const int from = std::max(m_left, b.left);
								const int to = std::min(m_right, b.right);
								if(inside && to > from)
									std::copy_n(m_image.px->row(y - b.top) + (from - b.left), to - from, &m_copy[from - m_left]);

								return m_copy.data();
							}

						private:
							raster_image m_image;
							raster::area m_bounds;
							int m_left;
							int m_right;
							std::vector<uint32_t> m_copy;
					};

					// Each pixel through f, once for equal neighbours.
					template<class F>
					raster_image mapped(const raster_image& source, const F& f)
					{
						const raster_image in = plain(source);
						raster_image out = blank(bounds_of(in));
						if(!out.px) return out;

						for(uint32_t y = 0; y < in.px->height(); ++y)
						{
							const uint32_t* from = in.px->row(y);
							uint32_t* to = out.px->row(y);
							uint32_t last = from[0];
							uint32_t result = store(f(load(last)));

							for(uint32_t x = 0; x < in.px->width(); ++x)
							{
								if(from[x] != last)
								{
									last = from[x];
									result = store(f(load(last)));
								}

								to[x] = result;
							}
						}

						return out;
					}

					// The pixels of two images at the same place through f.
					template<class F>
					raster_image combined(const raster_image& a, const raster_image& b, const raster::area& area, const F& f)
					{
						raster_image out = blank(area);
						if(!out.px) return out;

						row_reader first(a, area.left, area.right);
						row_reader second(b, area.left, area.right);
						const int w = area.right - area.left;

						for(int y = area.top; y < area.bottom; ++y)
						{
							const uint32_t* p = first.row(y);
							const uint32_t* q = second.row(y);
							uint32_t* to = out.px->row(y - area.top);

							for(int x = 0; x < w; ++x)
								to[x] = store(f(load(p[x]), load(q[x])));
						}

						return out;
					}

					// the image's premultiplied pixel at x, y of the shared space; clear outside it
					__m128 at(const raster_image& r, int x, int y)
					{
						if(!r.px) return _mm_setzero_ps();

						const int lx = x - r.x;
						const int ly = y - r.y;
						if(lx < 0 || ly < 0 || lx >= static_cast<int>(r.px->width()) || ly >= static_cast<int>(r.px->height()))
							return _mm_setzero_ps();

						return r.px->texel(lx, ly);
					}

					// r at any point, between pixel centres; transparent past its edges as Direct2D has it
					__m128 bilinear(const raster_image& r, point p)
					{
						const float fx = p.x - 0.5f;
						const float fy = p.y - 0.5f;
						const int x = static_cast<int>(std::floor(fx));
						const int y = static_cast<int>(std::floor(fy));
						const __m128 wx = _mm_set1_ps(fx - x);
						const __m128 wy = _mm_set1_ps(fy - y);

						const auto mix = [](__m128 a, __m128 b, __m128 t)
						{
							return _mm_add_ps(a, _mm_mul_ps(_mm_sub_ps(b, a), t));
						};

						return mix(mix(at(r, x, y), at(r, x + 1, y), wx), mix(at(r, x, y + 1), at(r, x + 1, y + 1), wx), wy);
					}

					float luminosity(float r, float g, float b)
					{
						return 0.3f * r + 0.59f * g + 0.11f * b;
					}

					// the separable blend function of straight colours
					float blend_channel(blend_mode mode, float s, float d)
					{
						switch(mode)
						{
						case blend_mode::multiply:
							return s * d;
						case blend_mode::screen:
							return s + d - s * d;
						case blend_mode::darken:
							return std::min(s, d);
						case blend_mode::lighten:
							return std::max(s, d);
						case blend_mode::color_burn:
							return d >= 1 ? 1 : s <= 0 ? 0 : 1 - std::min(1.0f, (1 - d) / s);
						case blend_mode::linear_burn:
							return std::max(0.0f, s + d - 1);
						case blend_mode::color_dodge:
							return d <= 0 ? 0 : s >= 1 ? 1 : std::min(1.0f, d / (1 - s));
						case blend_mode::linear_dodge:
							return std::min(1.0f, s + d);
						case blend_mode::overlay:
							return d <= 0.5f ? 2 * s * d : 1 - 2 * (1 - s) * (1 - d);
						case blend_mode::soft_light:
						{
							if(s <= 0.5f) return d - (1 - 2 * s) * d * (1 - d);

							const float g = d <= 0.25f ? ((16 * d - 12) * d + 4) * d : std::sqrt(d);
							return d + (2 * s - 1) * (g - d);
						}
						case blend_mode::hard_light:
							return s <= 0.5f ? 2 * s * d : 1 - 2 * (1 - s) * (1 - d);
						case blend_mode::vivid_light:
							return s <= 0.5f ? blend_channel(blend_mode::color_burn, 2 * s, d)
							                 : blend_channel(blend_mode::color_dodge, 2 * s - 1, d);
						case blend_mode::linear_light:
							return std::clamp(d + 2 * s - 1, 0.0f, 1.0f);
						case blend_mode::pin_light:
							return s <= 0.5f ? std::min(d, 2 * s) : std::max(d, 2 * s - 1);
						case blend_mode::hard_mix:
							return s + d >= 1 ? 1.0f : 0.0f;
						case blend_mode::difference:
							return std::abs(s - d);
						case blend_mode::exclusion:
							return s + d - 2 * s * d;
						case blend_mode::subtract:
							return std::max(0.0f, d - s);
						case blend_mode::division:
							return s <= 0 ? 1 : std::min(1.0f, d / s);
						default:
							return s;
						}
					}

					void set_luminosity(float& r, float& g, float& b, float l)
					{
						const float d = l - luminosity(r, g, b);
						r += d;
						g += d;
						b += d;

						const float lum = luminosity(r, g, b);
						const float lo = std::min({r, g, b});
						const float hi = std::max({r, g, b});

						if(lo < 0)
						{
							r = lum + (r - lum) * lum / (lum - lo);
							g = lum + (g - lum) * lum / (lum - lo);
							b = lum + (b - lum) * lum / (lum - lo);
						}

						if(hi > 1)
						{
							r = lum + (r - lum) * (1 - lum) / (hi - lum);
							g = lum + (g - lum) * (1 - lum) / (hi - lum);
							b = lum + (b - lum) * (1 - lum) / (hi - lum);
						}
					}

					void set_saturation(float& r, float& g, float& b, float sat)
					{
						float* c[3] = {&r, &g, &b};
						std::sort(c, c + 3, [](float* x, float* y) { return *x < *y; });

						if(*c[2] > *c[0])
						{
							*c[1] = (*c[1] - *c[0]) * sat / (*c[2] - *c[0]);
							*c[2] = sat;
						}
						else
						{
							*c[1] = 0;
							*c[2] = 0;
						}

						*c[0] = 0;
					}

					// W3C compositing: the blend of the straight colours where both are, each alone where only it is
					rgba blend(blend_mode mode, const rgba& s, const rgba& d)
					{
						const float sa = s.a;
						const float da = d.a;
						if(sa <= 0) return d;
						if(da <= 0) return s;

						float sr = s.r / sa;
						float sg = s.g / sa;
						float sb = s.b / sa;
						float dr = d.r / da;
						float dg = d.g / da;
						float db = d.b / da;

						float r = 0;
						float g = 0;
						float b = 0;

						switch(mode)
						{
						case blend_mode::hue:
							r = sr;
							g = sg;
							b = sb;
							set_saturation(r, g, b, std::max({dr, dg, db}) - std::min({dr, dg, db}));
							set_luminosity(r, g, b, luminosity(dr, dg, db));
							break;
						case blend_mode::saturation:
							r = dr;
							g = dg;
							b = db;
							set_saturation(r, g, b, std::max({sr, sg, sb}) - std::min({sr, sg, sb}));
							set_luminosity(r, g, b, luminosity(dr, dg, db));
							break;
						case blend_mode::color:
							r = sr;
							g = sg;
							b = sb;
							set_luminosity(r, g, b, luminosity(dr, dg, db));
							break;
						case blend_mode::luminosity:
							r = dr;
							g = dg;
							b = db;
							set_luminosity(r, g, b, luminosity(sr, sg, sb));
							break;
						case blend_mode::darker_color:
						case blend_mode::lighter_color:
						{
							const bool source = (luminosity(sr, sg, sb) < luminosity(dr, dg, db)) == (mode == blend_mode::darker_color);

							r = source ? sr : dr;
							g = source ? sg : dg;
							b = source ? sb : db;
							break;
						}
						default:
							r = blend_channel(mode, sr, dr);
							g = blend_channel(mode, sg, dg);
							b = blend_channel(mode, sb, db);
							break;
						}

						const float both = sa * da;
						return {s.r * (1 - da) + d.r * (1 - sa) + both * r, s.g * (1 - da) + d.g * (1 - sa) + both * g,
						        s.b * (1 - da) + d.b * (1 - sa) + both * b, sa + da - both};
					}

					// p[i] becomes the largest (or smallest) of p[i] and p[i + step], for i below count
					void extremes(uint32_t* p, size_t step, size_t count, bool largest)
					{
						size_t i = 0;
						for(; i + 4 <= count; i += 4)
						{
							__m128i* at = reinterpret_cast<__m128i*>(p + i);
							const __m128i a = _mm_loadu_si128(at);
							const __m128i b = _mm_loadu_si128(reinterpret_cast<const __m128i*>(p + i + step));

							_mm_storeu_si128(at, largest ? _mm_max_epu8(a, b) : _mm_min_epu8(a, b));
						}

						for(; i < count; ++i)
						{
							const __m128i a = _mm_cvtsi32_si128(static_cast<int>(p[i]));
							const __m128i b = _mm_cvtsi32_si128(static_cast<int>(p[i + step]));
							p[i] = static_cast<uint32_t>(_mm_cvtsi128_si32(largest ? _mm_max_epu8(a, b) : _mm_min_epu8(a, b)));
						}
					}

					// Of n values, unit pixels each: value i becomes the largest (or smallest) of the length values from it on.
					// Windows of 1, 2, 4... values come from two halves, the last one from two that overlap.
					void window_extremes(uint32_t* p, size_t unit, size_t n, size_t length, bool largest)
					{
						size_t size = 1;
						for(; size * 2 <= length; size *= 2)
							extremes(p, size * unit, (n - size * 2 + 1) * unit, largest);

						if(size < length) extremes(p, (length - size) * unit, (n - length + 1) * unit, largest);
					}
				} // namespace

				raster_image plain(const raster_image& source)
				{
					if(!source.px || source.px->alpha_mode() == alpha::premultiplied) return source;

					raster_image out = blank(bounds_of(source));
					if(!out.px) return out;

					for(uint32_t y = 0; y < out.px->height(); ++y)
						for(uint32_t x = 0; x < out.px->width(); ++x)
							out.px->row(y)[x] = store(source.px->texel(x, y));

					return out;
				}

				raster_image morphed(const raster_image& source, int rx, int ry, bool dilate)
				{
					rx = std::max(rx, 0);
					ry = std::max(ry, 0);
					const raster::area b = bounds_of(source);
					if(is_empty(b) || (rx == 0 && ry == 0)) return source;

					const raster::area area = dilate ? raster::area{b.left - rx, b.top - ry, b.right + rx, b.bottom + ry} : b;
					const int w = area.right - area.left;
					const int h = area.bottom - area.top;

					// the area and the pixels its windows read around it
					const size_t stride = size_t(w) + 2 * rx;
					const size_t rows = size_t(h) + 2 * ry;
					std::vector<uint32_t> px(stride * rows, 0);

					const raster_image in = plain(source);
					for(int y = b.top; y < b.bottom; ++y)
					{
						const size_t at = size_t(y - area.top + ry) * stride + (b.left - area.left + rx);
						std::copy_n(in.px->row(y - b.top), b.right - b.left, &px[at]);
					}

					for(size_t y = 0; y < rows; ++y)
						window_extremes(&px[y * stride], 1, stride, 2 * size_t(rx) + 1, dilate);

					window_extremes(px.data(), stride, rows, 2 * size_t(ry) + 1, dilate);

					raster_image out = blank(area);
					for(int y = 0; y < h; ++y)
						std::copy_n(&px[y * stride], w, out.px->row(y));

					return out;
				}

				raster_image cropped(const raster_image& source, const rect& r)
				{
					const raster::area from = bounds_of(source);
					const raster::area area = intersect(from, raster::outward(r));
					if(is_empty(area)) return {};

					const raster_image in = plain(source);
					const int w = area.right - area.left;
					const int h = area.bottom - area.top;
					if(w == from.right - from.left && h == from.bottom - from.top) return in;

					raster_image out = blank(area);
					for(int y = 0; y < h; ++y)
						std::copy_n(in.px->row(area.top - from.top + y) + (area.left - from.left), w, out.px->row(y));

					return out;
				}

				raster_image transformed(const raster_image& source, const matrix& m, interpolation filter)
				{
					if(!source.px) return source;

					// moved by whole pixels
					const bool moved = m.m11 == 1 && m.m12 == 0 && m.m21 == 0 && m.m22 == 1;
					if(moved && m.dx == std::floor(m.dx) && m.dy == std::floor(m.dy))
						return {source.px, source.x + static_cast<int>(m.dx), source.y + static_cast<int>(m.dy)};

					const raster::area from = bounds_of(source);
					const rect to = m.bounds({static_cast<float>(from.left), static_cast<float>(from.top), static_cast<float>(from.right),
					                          static_cast<float>(from.bottom)});
					const raster::area b = {static_cast<int>(std::floor(to.left)), static_cast<int>(std::floor(to.top)),
					                        static_cast<int>(std::ceil(to.right)), static_cast<int>(std::ceil(to.bottom))};

					matrix back = m;
					if(!back.invert()) return {};

					raster_image out = blank(b);
					if(!out.px) return out;

					const bool nearest = filter == interpolation::nearest;
					for(int y = b.top; y < b.bottom; ++y)
					{
						for(int x = b.left; x < b.right; ++x)
						{
							const point p = back.apply({x + 0.5f, y + 0.5f});
							const __m128 c = nearest ? at(source, static_cast<int>(std::floor(p.x)), static_cast<int>(std::floor(p.y)))
							                         : bilinear(source, p);

							out.px->row(y - b.top)[x - b.left] = store(c);
						}
					}

					return out;
				}

				raster_image tinted(const raster_image& source, const color& c)
				{
					const __m128 tint = _mm_setr_ps(c.r * c.a, c.g * c.a, c.b * c.a, c.a);
					return mapped(source, [&](__m128 p) { return _mm_mul_ps(tint, alphas(p)); });
				}

				raster_image faded(const raster_image& source, float opacity)
				{
					const __m128 k = _mm_set1_ps(opacity);
					return mapped(source, [&](__m128 p) { return _mm_mul_ps(p, k); });
				}

				raster_image color_matrix(const raster_image& source, const float (&m)[20], bool clamp)
				{
					const __m128 zero = _mm_setzero_ps();
					const __m128 one = _mm_set1_ps(1);
					const __m128 r = _mm_loadu_ps(m);
					const __m128 g = _mm_loadu_ps(m + 4);
					const __m128 b = _mm_loadu_ps(m + 8);
					const __m128 a = _mm_loadu_ps(m + 12);
					const __m128 added = _mm_loadu_ps(m + 16);

					// on straight colors
					const auto changed = [&](__m128 p)
					{
						const __m128 alpha = alphas(p);
						const __m128 c = alpha_of(p) > 0 ? _mm_div_ps(p, alpha) : zero;

						__m128 o = _mm_add_ps(_mm_mul_ps(alpha, a), added);
						o = _mm_add_ps(o, _mm_mul_ps(_mm_shuffle_ps(c, c, _MM_SHUFFLE(0, 0, 0, 0)), r));
						o = _mm_add_ps(o, _mm_mul_ps(_mm_shuffle_ps(c, c, _MM_SHUFFLE(1, 1, 1, 1)), g));
						o = _mm_add_ps(o, _mm_mul_ps(_mm_shuffle_ps(c, c, _MM_SHUFFLE(2, 2, 2, 2)), b));

						const __m128 within = _mm_min_ps(_mm_max_ps(o, zero), one);
						return _mm_mul_ps(with_alpha(clamp ? within : o, 1), alphas(within));
					};

					return mapped(source, changed);
				}

				raster_image table_transfer(const raster_image& source, const std::vector<float>& tables)
				{
					if(tables.size() < 4 * 256) return source;

					const auto value = [&](int channel, float v)
					{
						const int i = std::clamp(static_cast<int>(v * 255 + 0.5f), 0, 255);
						return std::clamp(tables[size_t(channel) * 256 + i], 0.0f, 1.0f);
					};

					// on straight colors
					const auto changed = [&](__m128 p)
					{
						rgba c;
						_mm_storeu_ps(&c.r, p);

						const float k = c.a > 0 ? 1 / c.a : 0;
						const float a = value(3, c.a);
						return _mm_setr_ps(value(0, c.r * k) * a, value(1, c.g * k) * a, value(2, c.b * k) * a, a);
					};

					return mapped(source, changed);
				}

				raster_image masked(const raster_image& source, const raster_image& mask)
				{
					const raster::area area = bounds_of(source);
					raster_image out = blank(area);
					if(!out.px) return out;

					row_reader pixels(source, area.left, area.right);
					row_reader masks(mask, area.left, area.right);
					const int w = area.right - area.left;

					for(int y = area.top; y < area.bottom; ++y)
					{
						const uint32_t* p = pixels.row(y);
						const uint32_t* q = masks.row(y);
						uint32_t* to = out.px->row(y - area.top);

						int x = 0;
						for(; x + 4 <= w; x += 4)
						{
							const __m128i four = _mm_loadu_si128(reinterpret_cast<const __m128i*>(p + x));
							const __m128i alphas = _mm_loadu_si128(reinterpret_cast<const __m128i*>(q + x));
							_mm_storeu_si128(reinterpret_cast<__m128i*>(to + x), masked_pixels(four, alphas));
						}

						for(; x < w; ++x)
						{
							const __m128i one =
								masked_pixels(_mm_cvtsi32_si128(static_cast<int>(p[x])), _mm_cvtsi32_si128(static_cast<int>(q[x])));
							to[x] = static_cast<uint32_t>(_mm_cvtsi128_si32(one));
						}
					}

					return out;
				}

				raster_image arithmetic(const raster_image& d, const raster_image& s, const float (&k)[4])
				{
					const __m128 k1 = _mm_set1_ps(k[0]);
					const __m128 k2 = _mm_set1_ps(k[1]);
					const __m128 k3 = _mm_set1_ps(k[2]);
					const __m128 k4 = _mm_set1_ps(k[3]);

					const auto mix = [&](__m128 p, __m128 q)
					{
						const __m128 both = _mm_add_ps(_mm_mul_ps(_mm_mul_ps(p, q), k1), k4);
						return _mm_add_ps(both, _mm_add_ps(_mm_mul_ps(p, k2), _mm_mul_ps(q, k3)));
					};

					return combined(s, d, united(bounds_of(d), bounds_of(s)), mix);
				}

				raster_image blended(const raster_image& d, const raster_image& s, blend_mode mode)
				{
					const raster::area area = united(bounds_of(d), bounds_of(s));

					// what each shows where the other isn't
					const auto apart = [one = _mm_set1_ps(1)](__m128 p, __m128 q)
					{
						return _mm_add_ps(_mm_mul_ps(p, _mm_sub_ps(one, alphas(q))), _mm_mul_ps(q, _mm_sub_ps(one, alphas(p))));
					};

					switch(mode)
					{
					case blend_mode::multiply:
						return combined(s, d, area, [&](__m128 p, __m128 q) { return _mm_add_ps(apart(p, q), _mm_mul_ps(p, q)); });

					case blend_mode::screen:
						return combined(s, d, area, [](__m128 p, __m128 q) { return _mm_sub_ps(_mm_add_ps(p, q), _mm_mul_ps(p, q)); });

					case blend_mode::darken:
					case blend_mode::lighten:
					{
						const bool dark = mode == blend_mode::darken;
						const auto f = [&](__m128 p, __m128 q)
						{
							const __m128 source = _mm_mul_ps(p, alphas(q));
							const __m128 dest = _mm_mul_ps(q, alphas(p));
							return _mm_add_ps(apart(p, q), dark ? _mm_min_ps(source, dest) : _mm_max_ps(source, dest));
						};

						return combined(s, d, area, f);
					}
					default:
					{
						const auto f = [&](__m128 p, __m128 q)
						{
							rgba source;
							rgba dest;
							_mm_storeu_ps(&source.r, p);
							_mm_storeu_ps(&dest.r, q);

							const rgba c = blend(mode, source, dest);
							return _mm_loadu_ps(&c.r);
						};

						return combined(s, d, area, f);
					}
					}
				}

				raster_image composited(std::span<const raster_image> inputs, composite mode)
				{
					if(inputs.size() == 1) return inputs[0];

					raster::area area;
					for(const raster_image& image : inputs)
						area = united(area, bounds_of(image));

					raster_image out = blank(area);
					if(!out.px) return out;

					const int w = area.right - area.left;
					std::vector<rgba> colors(w);

					for(size_t i = 0; i < inputs.size(); ++i)
					{
						row_reader reader(inputs[i], area.left, area.right);
						for(int y = area.top; y < area.bottom; ++y)
						{
							const uint32_t* from = reader.row(y);
							uint32_t* to = out.px->row(y - area.top);

							if(i == 0)
							{
								std::copy_n(from, w, to);
								continue;
							}

							for(int x = 0; x < w; ++x)
								colors[x] = unpack(from[x]);

							composite_row(to, w, colors.data(), mode);
						}
					}

					return out;
				}
			} // namespace cpu
		} // namespace draw
	} // namespace display
} // namespace yurba
