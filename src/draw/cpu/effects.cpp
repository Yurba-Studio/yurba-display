#include "cpu.h"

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
					struct bounds
					{
							int left = 0;
							int top = 0;
							int right = 0;
							int bottom = 0;

							bool empty() const { return right <= left || bottom <= top; }
					};

					bounds bounds_of(const raster_image& r)
					{
						if(!r.px) return {};

						return {r.x, r.y, r.x + static_cast<int>(r.px->width()), r.y + static_cast<int>(r.px->height())};
					}

					bounds united(const bounds& a, const bounds& b)
					{
						if(a.empty()) return b;
						if(b.empty()) return a;

						return {std::min(a.left, b.left), std::min(a.top, b.top), std::max(a.right, b.right), std::max(a.bottom, b.bottom)};
					}

					raster_image blank(const bounds& b)
					{
						if(b.empty()) return {};

						const uint32_t w = static_cast<uint32_t>(b.right - b.left);
						const uint32_t h = static_cast<uint32_t>(b.bottom - b.top);
						return {std::make_shared<pixmap>(w, h, alpha::premultiplied), b.left, b.top};
					}

					// the image's premultiplied pixel at x, y of the shared space; clear outside it
					rgba at(const raster_image& r, int x, int y)
					{
						if(!r.px) return {};

						const int lx = x - r.x;
						const int ly = y - r.y;
						if(lx < 0 || ly < 0 || lx >= static_cast<int>(r.px->width()) || ly >= static_cast<int>(r.px->height())) return {};

						return r.px->texel(lx, ly);
					}

					// r at any point, between pixel centres; transparent past its edges as Direct2D has it
					rgba bilinear(const raster_image& r, point p)
					{
						const float fx = p.x - 0.5f;
						const float fy = p.y - 0.5f;
						const int x = static_cast<int>(std::floor(fx));
						const int y = static_cast<int>(std::floor(fy));
						const float wx = fx - x;
						const float wy = fy - y;

						const rgba c00 = at(r, x, y);
						const rgba c10 = at(r, x + 1, y);
						const rgba c01 = at(r, x, y + 1);
						const rgba c11 = at(r, x + 1, y + 1);
						const auto mix = [&](float a, float b, float c, float d)
						{
							const float top = a * (1 - wx) + b * wx;
							const float bottom = c * (1 - wx) + d * wx;
							return top * (1 - wy) + bottom * wy;
						};

						return {mix(c00.r, c10.r, c01.r, c11.r), mix(c00.g, c10.g, c01.g, c11.g), mix(c00.b, c10.b, c01.b, c11.b),
						        mix(c00.a, c10.a, c01.a, c11.a)};
					}

					// a pass of a gaussian blur along rows (or columns), into out; edge goes on with the edge pixels past the ends
					void gauss_pass(const std::vector<rgba>& in, std::vector<rgba>& out, int w, int h, const std::vector<float>& kernel,
					                bool rows, bool edge)
					{
						const int radius = static_cast<int>(kernel.size() / 2);
						const int length = rows ? w : h;
						const int lines = rows ? h : w;
						const size_t step = rows ? 1 : size_t(w);
						for(int line = 0; line < lines; ++line)
						{
							const size_t first = rows ? size_t(line) * w : size_t(line);
							for(int i = 0; i < length; ++i)
							{
								rgba sum = {};
								for(int k = -radius; k <= radius; ++k)
								{
									int at = i + k;
									if(edge) at = std::clamp(at, 0, length - 1);
									if(at < 0 || at >= length) continue;

									const rgba& c = in[first + at * step];
									const float wk = kernel[k + radius];
									sum.r += wk * c.r;
									sum.g += wk * c.g;
									sum.b += wk * c.b;
									sum.a += wk * c.a;
								}

								out[first + i * step] = sum;
							}
						}
					}

					// a gaussian blur to 3 sigma: soft grows the image by that, a hard border keeps its bounds
					raster_image blurred(const raster_image& in, float sigma, bool soft, bool across = true, bool down = true)
					{
						if(!in.px || sigma <= 0) return in;

						const int radius = static_cast<int>(std::ceil(3 * sigma));
						std::vector<float> kernel(size_t(2 * radius + 1));
						float total = 0;
						for(int k = -radius; k <= radius; ++k)
						{
							kernel[k + radius] = std::exp(-0.5f * k * k / (sigma * sigma));
							total += kernel[k + radius];
						}

						for(float& k : kernel)
							k /= total;

						const int margin = soft ? radius : 0;
						const bounds b = bounds_of(in);
						const int mx = across ? margin : 0;
						const int my = down ? margin : 0;
						const bounds out_b = {b.left - mx, b.top - my, b.right + mx, b.bottom + my};
						const int w = out_b.right - out_b.left;
						const int h = out_b.bottom - out_b.top;

						std::vector<rgba> one(size_t(w) * h);
						std::vector<rgba> two(one.size());
						for(int y = 0; y < h; ++y)
							for(int x = 0; x < w; ++x)
								one[size_t(y) * w + x] = at(in, out_b.left + x, out_b.top + y);

						if(across)
						{
							gauss_pass(one, two, w, h, kernel, true, !soft);
							one.swap(two);
						}

						if(down)
						{
							gauss_pass(one, two, w, h, kernel, false, !soft);
							one.swap(two);
						}

						raster_image out = blank(out_b);
						for(int y = 0; y < h; ++y)
							for(int x = 0; x < w; ++x)
								out.px->row(y)[x] = pack(one[size_t(y) * w + x]);

						return out;
					}

					// each channel's largest (dilate) or smallest value within r pixels along x or y
					raster_image morphed(const raster_image& in, int r, bool vertical, bool dilate)
					{
						if(!in.px || r <= 0) return in;

						const int mx = dilate && !vertical ? r : 0;
						const int my = dilate && vertical ? r : 0;
						const bounds b = bounds_of(in);
						const bounds out_b = {b.left - mx, b.top - my, b.right + mx, b.bottom + my};
						raster_image out = blank(out_b);
						for(int y = out_b.top; y < out_b.bottom; ++y)
						{
							for(int x = out_b.left; x < out_b.right; ++x)
							{
								rgba best = at(in, x, y);
								for(int k = -r; k <= r; ++k)
								{
									const rgba c = vertical ? at(in, x, y + k) : at(in, x + k, y);
									if(dilate)
										best = {std::max(best.r, c.r), std::max(best.g, c.g), std::max(best.b, c.b), std::max(best.a, c.a)};
									else
										best = {std::min(best.r, c.r), std::min(best.g, c.g), std::min(best.b, c.b), std::min(best.a, c.a)};
								}

								out.px->row(y - out_b.top)[x - out_b.left] = pack(best);
							}
						}

						return out;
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

					class cpu_effect : public effect, public source_image, public std::enable_shared_from_this<cpu_effect>
					{
						public:
							explicit cpu_effect(kind k) : m_kind(k) {}

							void set_input(uint32_t index, image* input) override
							{
								if(m_inputs.size() <= index) m_inputs.resize(index + 1);

								m_inputs[index] = {input, keep(input)};
							}

							void set_blur(float standard_deviation) override { m_sigma = standard_deviation; }

							void set_hard_border(bool hard) override { m_hard = hard; }

							void set_shadow_color(const color& c) override { m_color = c; }

							void set_shadow_quality(bool) override {}

							void set_color_matrix(const float (&m)[20], bool clamp_output) override
							{
								std::copy(m, m + 20, m_matrix);
								m_clamp = clamp_output;
							}

							void set_opacity(float opacity) override { m_opacity = opacity; }

							void set_crop(const rect& r) override { m_crop = r; }

							void set_affine(const matrix& m, interpolation filter) override
							{
								m_affine = m;
								m_filter = filter;
							}

							void set_blend(blend_mode mode) override { m_blend = mode; }

							void set_composite(composite mode) override { m_composite = mode; }

							void set_vertical(bool vertical) override { m_vertical = vertical; }

							void set_tables(const float (&tables)[4][256]) override
							{
								m_tables.assign(&tables[0][0], &tables[0][0] + 4 * 256);
							}

							void set_morphology(int rx, int ry, bool dilate) override
							{
								m_rx = rx;
								m_ry = ry;
								m_dilate = dilate;
							}

							void set_arithmetic(const float (&k)[4]) override { std::copy(k, k + 4, m_arithmetic); }

							raster_image evaluate() override;

						private:
							raster_image input(size_t i)
							{
								if(i >= m_inputs.size() || !m_inputs[i].raw) return {};

								return cpu::evaluate(*m_inputs[i].raw);
							}

							struct slot
							{
									image* raw = nullptr;
									std::shared_ptr<image> owned;
							};

							raster_image color_matrix(const raster_image& in) const;
							raster_image affine(const raster_image& in) const;
							raster_image table_transfer(const raster_image& in) const;
							raster_image arithmetic(const raster_image& d, const raster_image& s) const;

							kind m_kind;
							std::vector<slot> m_inputs;
							float m_sigma = 3;
							bool m_hard = false;
							color m_color = {0, 0, 0, 1};
							float m_matrix[20] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
							bool m_clamp = false;
							float m_opacity = 1;
							rect m_crop = rect::infinite();
							matrix m_affine;
							interpolation m_filter = interpolation::linear;
							blend_mode m_blend = blend_mode::multiply;
							composite m_composite = composite::source_over;
							bool m_vertical = false;
							// 256 values of each channel
							std::vector<float> m_tables;
							int m_rx = 0;
							int m_ry = 0;
							bool m_dilate = false;
							float m_arithmetic[4] = {0, 0, 0, 0};
					};

					raster_image cpu_effect::color_matrix(const raster_image& in) const
					{
						if(!in.px) return in;

						raster_image out = blank(bounds_of(in));
						const float* m = m_matrix;
						for(uint32_t y = 0; y < in.px->height(); ++y)
						{
							for(uint32_t x = 0; x < in.px->width(); ++x)
							{
								// on straight colours
								const rgba p = in.px->texel(x, y);
								const float a = p.a;
								const float v[4] = {a > 0 ? p.r / a : 0, a > 0 ? p.g / a : 0, a > 0 ? p.b / a : 0, a};

								float o[4];
								for(int j = 0; j < 4; ++j)
								{
									o[j] = v[0] * m[j] + v[1] * m[4 + j] + v[2] * m[8 + j] + v[3] * m[12 + j] + m[16 + j];
									if(m_clamp) o[j] = std::clamp(o[j], 0.0f, 1.0f);
								}

								const float oa = std::clamp(o[3], 0.0f, 1.0f);
								out.px->row(y)[x] = pack({o[0] * oa, o[1] * oa, o[2] * oa, oa});
							}
						}

						return out;
					}

					raster_image cpu_effect::affine(const raster_image& in) const
					{
						if(!in.px) return in;

						const rect from = {static_cast<float>(in.x), static_cast<float>(in.y), static_cast<float>(in.x + in.px->width()),
						                   static_cast<float>(in.y + in.px->height())};
						const rect to = m_affine.bounds(from);
						const bounds b = {static_cast<int>(std::floor(to.left)), static_cast<int>(std::floor(to.top)),
						                  static_cast<int>(std::ceil(to.right)), static_cast<int>(std::ceil(to.bottom))};

						matrix back = m_affine;
						if(!back.invert()) return {};

						const bool nearest = m_filter == interpolation::nearest;
						const auto whole = [](float v)
						{
							return static_cast<int>(std::floor(v));
						};

						raster_image out = blank(b);
						if(!out.px) return out;

						for(int y = b.top; y < b.bottom; ++y)
						{
							for(int x = b.left; x < b.right; ++x)
							{
								const point p = back.apply({x + 0.5f, y + 0.5f});
								out.px->row(y - b.top)[x - b.left] = pack(nearest ? at(in, whole(p.x), whole(p.y)) : bilinear(in, p));
							}
						}

						return out;
					}

					raster_image cpu_effect::table_transfer(const raster_image& in) const
					{
						if(!in.px || m_tables.empty()) return in;

						const auto value = [this](int channel, float v)
						{
							const int i = std::clamp(static_cast<int>(std::lround(v * 255)), 0, 255);
							return std::clamp(m_tables[size_t(channel) * 256 + i], 0.0f, 1.0f);
						};

						raster_image out = blank(bounds_of(in));
						for(uint32_t y = 0; y < in.px->height(); ++y)
						{
							for(uint32_t x = 0; x < in.px->width(); ++x)
							{
								const rgba p = in.px->texel(x, y);
								const float k = p.a > 0 ? 1 / p.a : 0;
								const float a = value(3, p.a);
								out.px->row(y)[x] = pack({value(0, p.r * k) * a, value(1, p.g * k) * a, value(2, p.b * k) * a, a});
							}
						}

						return out;
					}

					raster_image cpu_effect::arithmetic(const raster_image& d, const raster_image& s) const
					{
						const bounds b = united(bounds_of(d), bounds_of(s));
						raster_image out = blank(b);
						if(!out.px) return out;

						const auto mix = [this](float source, float dest)
						{
							const float* k = m_arithmetic;
							return std::clamp(k[0] * source * dest + k[1] * source + k[2] * dest + k[3], 0.0f, 1.0f);
						};

						for(int y = b.top; y < b.bottom; ++y)
						{
							for(int x = b.left; x < b.right; ++x)
							{
								const rgba p = at(s, x, y);
								const rgba q = at(d, x, y);
								out.px->row(y - b.top)[x - b.left] = pack({mix(p.r, q.r), mix(p.g, q.g), mix(p.b, q.b), mix(p.a, q.a)});
							}
						}

						return out;
					}

					raster_image cpu_effect::evaluate()
					{
						switch(m_kind)
						{
						case kind::gaussian_blur:
							return blurred(input(0), m_sigma, !m_hard);
						case kind::shadow:
						{
							raster_image b = blurred(input(0), m_sigma, true);
							if(!b.px) return b;

							const rgba c = premultiplied(m_color, 1);
							for(uint32_t y = 0; y < b.px->height(); ++y)
							{
								uint32_t* row = b.px->row(y);
								for(uint32_t x = 0; x < b.px->width(); ++x)
								{
									const float a = (row[x] >> 24) / 255.0f;
									row[x] = pack({c.r * a, c.g * a, c.b * a, c.a * a});
								}
							}

							return b;
						}
						case kind::directional_blur:
							return blurred(input(0), m_sigma, !m_hard, !m_vertical, m_vertical);
						case kind::table_transfer:
							return table_transfer(input(0));
						case kind::morphology:
							return morphed(morphed(input(0), m_rx, false, m_dilate), m_ry, true, m_dilate);
						case kind::arithmetic:
							// input 0 is the destination, input 1 the source
							return arithmetic(input(0), input(1));
						case kind::color_matrix:
							return color_matrix(input(0));
						case kind::opacity:
						{
							raster_image in = input(0);
							if(!in.px) return in;

							raster_image out = blank(bounds_of(in));
							for(uint32_t y = 0; y < in.px->height(); ++y)
							{
								for(uint32_t x = 0; x < in.px->width(); ++x)
								{
									const rgba p = in.px->texel(x, y);
									out.px->row(y)[x] = pack({p.r * m_opacity, p.g * m_opacity, p.b * m_opacity, p.a * m_opacity});
								}
							}

							return out;
						}
						case kind::crop:
						{
							raster_image in = input(0);
							bounds b = bounds_of(in);
							b.left = std::max(b.left, static_cast<int>(std::floor(std::max(m_crop.left, -1e9f))));
							b.top = std::max(b.top, static_cast<int>(std::floor(std::max(m_crop.top, -1e9f))));
							b.right = std::min(b.right, static_cast<int>(std::ceil(std::min(m_crop.right, 1e9f))));
							b.bottom = std::min(b.bottom, static_cast<int>(std::ceil(std::min(m_crop.bottom, 1e9f))));

							raster_image out = blank(b);
							if(!out.px) return out;

							for(int y = b.top; y < b.bottom; ++y)
								for(int x = b.left; x < b.right; ++x)
									out.px->row(y - b.top)[x - b.left] = pack(at(in, x, y));

							return out;
						}
						case kind::affine:
							return affine(input(0));
						case kind::blend:
						{
							// input 0 is the destination, input 1 the source
							const raster_image d = input(0);
							const raster_image s = input(1);
							const bounds b = united(bounds_of(d), bounds_of(s));
							raster_image out = blank(b);
							if(!out.px) return out;

							for(int y = b.top; y < b.bottom; ++y)
								for(int x = b.left; x < b.right; ++x)
									out.px->row(y - b.top)[x - b.left] = pack(blend(m_blend, at(s, x, y), at(d, x, y)));

							return out;
						}
						case kind::composite:
						{
							std::vector<raster_image> in;
							bounds b;
							for(size_t i = 0; i < m_inputs.size(); ++i)
							{
								in.push_back(input(i));
								b = united(b, bounds_of(in.back()));
							}

							raster_image out = blank(b);
							if(!out.px) return out;

							std::vector<rgba> row(b.right - b.left);
							for(int y = b.top; y < b.bottom; ++y)
							{
								uint32_t* dst = out.px->row(y - b.top);
								for(int x = b.left; x < b.right; ++x)
									dst[x - b.left] = in.empty() ? 0 : pack(at(in[0], x, y));

								for(size_t i = 1; i < in.size(); ++i)
								{
									for(int x = b.left; x < b.right; ++x)
										row[x - b.left] = at(in[i], x, y);

									composite_row(dst, b.right - b.left, row.data(), m_composite);
								}
							}

							return out;
						}
						case kind::alpha_mask:
						{
							const raster_image in = input(0);
							const raster_image mask = input(1);
							raster_image out = blank(bounds_of(in));
							if(!out.px) return out;

							for(uint32_t y = 0; y < in.px->height(); ++y)
							{
								for(uint32_t x = 0; x < in.px->width(); ++x)
								{
									const rgba p = in.px->texel(x, y);
									const float k = at(mask, in.x + x, in.y + y).a;
									out.px->row(y)[x] = pack({p.r * k, p.g * k, p.b * k, p.a * k});
								}
							}

							return out;
						}
						}

						return {};
					}

					class recorded_image : public image, public source_image, public std::enable_shared_from_this<recorded_image>
					{
						public:
							explicit recorded_image(raster_image r) : m_raster(std::move(r)) {}

							raster_image evaluate() override { return m_raster; }

						private:
							raster_image m_raster;
					};
				} // namespace

				raster_image evaluate(image& i)
				{
					if(auto* px = dynamic_cast<pixmap*>(&i))
					{
						pixmap_ptr own = px->weak_from_this().lock();
						if(!own) own = std::make_shared<pixmap>(*px);

						return {own, 0, 0};
					}

					if(auto* s = dynamic_cast<source_image*>(&i)) return s->evaluate();

					return {};
				}

				std::shared_ptr<image> keep(image* i)
				{
					if(auto* px = dynamic_cast<pixmap*>(i)) return px->weak_from_this().lock();
					if(auto* e = dynamic_cast<cpu_effect*>(i)) return std::static_pointer_cast<effect>(e->weak_from_this().lock());
					if(auto* r = dynamic_cast<recorded_image*>(i)) return std::static_pointer_cast<image>(r->weak_from_this().lock());

					return nullptr;
				}

				effect_ptr create_effect(effect::kind k)
				{
					return std::make_shared<cpu_effect>(k);
				}

				std::shared_ptr<image> recorded(raster_image r)
				{
					return std::make_shared<recorded_image>(std::move(r));
				}
			} // namespace cpu
		} // namespace draw
	} // namespace display
} // namespace yurba
