#include "cpu.h"
#include "../box_shadow.h"
#include "../mesh.h"
#include "../gpu/atlas.h"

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
					using Microsoft::WRL::ComPtr;

					// larger text is filled from its outline
					constexpr float k_max_glyph_em = 160;

					// the part of a pixel centred on x that lies within [lo, hi]
					float span_cover(float x, float lo, float hi)
					{
						return std::clamp(x - lo + 0.5f, 0.0f, 1.0f) - std::clamp(x - hi + 0.5f, 0.0f, 1.0f);
					}

					struct clip_entry
					{
							rect area;
							// pushed as a layer: the transform wasn't axis-aligned
							bool layer = false;
					};

					struct layer_entry
					{
							// transparent outside touched
							pixmap_ptr px;
							raster::area touched;
							pixmap* below = nullptr;
							path mask;
							bool has_mask = false;
							bool mask_aliased = false;
							matrix mask_to_device;
							float opacity = 1;
							std::shared_ptr<paint> opacity_paint;
							matrix paint_to_device;
							rect content;
							rect clip;
							size_t clips = 0; // how many clips were there before it
					};

					class cpu_context : public context
					{
						public:
							cpu_context(point origin, std::function<void()> ended) : m_origin(origin), m_ended(std::move(ended)) {}

							void begin_draw() override { m_drawing = true; }

							bool end_draw() override
							{
								m_drawing = false;
								if(m_ended) m_ended();

								return true;
							}

							void set_target(image* target) override
							{
								m_target = dynamic_cast<pixmap*>(target);
								m_clips.clear();
								m_layers.clear();
								update_clip();
							}

							void flush() override {}

							uint64_t generation() const override { return 1; }

							void set_transform(const matrix& m) override
							{
								m_user = m;
								m_transform = m * matrix::translation(-m_origin.x, -m_origin.y);
							}

							matrix transform() const override { return m_user; }

							void set_primitive_blend(primitive_blend b) override { m_blend = b; }

							void set_text_antialias(text_antialias mode) override { m_text_antialias = mode; }

							void clear(const color& c) override
							{
								pixmap* t = target();
								if(!t) return;

								const raster::area a = clip_area();
								touch(a);

								const uint32_t v = pack(premultiplied(c, 1));
								for(int y = a.top; y < a.bottom; ++y)
									std::fill(t->row(y) + a.left, t->row(y) + a.right, v);
							}

							void fill_rect(const rect& r, const paint& p) override { fill_path(path::from_rect(r), p); }

							void stroke_rect(const rect& r, const paint& p, float width, const stroke* style) override
							{
								stroke_path(path::from_rect(r), p, width, style);
							}

							void fill_path(const path& s, const paint& p) override
							{
								m_lines.clear();
								fill_rule rule = fill_rule::nonzero;
								if(raster::flatten(s, m_transform, m_lines, rule)) fill_lines(p, rule);
							}

							void stroke_path(const path& s, const paint& p, float width, const stroke* style) override
							{
								stroke own = style ? *style : stroke{};

								// a hairline is a device pixel wide whatever the transform
								if(own.hairline)
								{
									own.hairline = false;

									const matrix& m = m_transform;
									const float scale = std::sqrt(std::abs(m.m11 * m.m22 - m.m12 * m.m21));
									width = scale > 0 ? 1 / scale : 1;
								}

								if(width <= 0) return;

								m_lines.clear();
								fill_rule rule = fill_rule::nonzero;
								if(raster::widen(s, m_transform, width, &own, m_lines, rule)) fill_lines(p, rule);
							}

							void fill_rounded_rect(const rect& r, float rx, float ry, const paint& p) override
							{
								fill_path(path::from_rounded_rect(r, rx, ry), p);
							}

							void stroke_rounded_rect(const rect& r, float rx, float ry, const paint& p, float width,
							                         const stroke* style) override
							{
								stroke_path(path::from_rounded_rect(r, rx, ry), p, width, style);
							}

							void draw_line(point from, point to, const paint& p, float width, const stroke* style) override
							{
								path line;
								line.move_to(from);
								line.line_to(to);
								stroke_path(line, p, width, style);
							}

							void fill_ellipse(point center, float rx, float ry, const paint& p) override
							{
								fill_path(path::from_ellipse(center, rx, ry), p);
							}

							void stroke_ellipse(point center, float rx, float ry, const paint& p, float width, const stroke* style) override
							{
								stroke_path(path::from_ellipse(center, rx, ry), p, width, style);
							}

							void draw_gradient_mesh(const std::vector<coons_patch>& patches) override;

							void draw_box_shadow(const box_shadow& s) override;

							void draw_glyphs(point origin, const glyph_run& run, const paint& p, const color& solid) override;

							void draw_text_layout(point origin, IDWriteTextLayout* layout, const paint& p) override
							{
								if(!layout) return;

								const auto glyphs = [&](const glyph_run& run, point at)
								{
									draw_glyphs(at, run, p, p.c);
								};

								const auto lines = [&](const rect& r)
								{
									fill_rect(r, p);
								};

								layout_runs(layout, origin, glyphs, lines);
							}

							void draw_bitmap(bitmap& b, const rect& dst, float opacity, interpolation filter, const rect* source) override
							{
								auto* px = dynamic_cast<pixmap*>(&b);
								if(!px || dst.empty()) return;

								const rect s =
									source ? *source : rect{0, 0, static_cast<float>(px->width()), static_cast<float>(px->height())};
								if(s.empty()) return;

								const bool cubic = filter == interpolation::cubic || filter == interpolation::high_quality_cubic;
								const matrix& m = m_transform;
								if(cubic && m.m12 == 0 && m.m21 == 0 && m.m11 > 0 && m.m22 > 0)
								{
									const rect d = m.bounds(dst);
									const raster::area area = intersect(raster::outward(d), clip_area());
									const raster_image r = resampled(*px, s, d, filter == interpolation::high_quality_cubic, area);
									if(!r.px) return;

									// the resampled pixels sit on device pixels
									matrix to_user = m;
									if(!to_user.invert()) return;

									to_user = matrix::translation(static_cast<float>(r.x), static_cast<float>(r.y)) * to_user;
									draw_pixels(*r.px, to_user, dst, opacity, interpolation::nearest, composite::source_over);
									return;
								}

								// the bitmap's space to the destination's
								const float sx = dst.width() / s.width();
								const float sy = dst.height() / s.height();
								const matrix to_dst = {sx, 0, 0, sy, dst.left - s.left * sx, dst.top - s.top * sy};

								draw_pixels(*px, to_dst, dst, opacity, filter, composite::source_over);
							}

							void draw_image(image& img, const point* offset, const rect* source, interpolation filter,
							                composite mode) override
							{
								raster_image r = evaluate(img);
								if(!r.px) return;

								const point at = offset ? *offset : point{};
								const matrix to_user = matrix::translation(at.x + r.x, at.y + r.y);

								rect area = {at.x + r.x, at.y + r.y, at.x + r.x + r.px->width(), at.y + r.y + r.px->height()};
								if(source)
								{
									area.left = std::max(area.left, at.x + source->left);
									area.top = std::max(area.top, at.y + source->top);
									area.right = std::min(area.right, at.x + source->right);
									area.bottom = std::min(area.bottom, at.y + source->bottom);
								}

								draw_pixels(*r.px, to_user, area, 1, filter, mode);
							}

							void push_clip(const rect& r, bool aliased) override
							{
								if(m_transform.axis_aligned())
								{
									rect d = m_transform.bounds(r);
									if(aliased)
									{
										d.left = std::round(d.left);
										d.top = std::round(d.top);
										d.right = std::round(d.right);
										d.bottom = std::round(d.bottom);
									}

									m_clips.push_back({d, false});
									update_clip();
									return;
								}

								// a turned clip is a layer with the rectangle as its mask
								path shape = path::from_rect(r);
								layer l;
								l.mask = &shape;
								l.mask_aliased = aliased;
								push_layer(l);
								m_clips.push_back({{}, true});
							}

							void pop_clip() override
							{
								if(m_clips.empty()) return;

								const bool layer = m_clips.back().layer;
								m_clips.pop_back();
								if(layer)
									pop_layer();
								else
									update_clip();
							}

							void push_layer(const layer& l) override;
							void pop_layer() override;

							bitmap_ptr create_bitmap(uint32_t width, uint32_t height, const bitmap_options& o, const void* pixels,
							                         uint32_t pitch) override
							{
								auto b = std::make_shared<pixmap>(width, height, o.mode);
								if(pixels) b->write(0, 0, width, height, pixels, pitch ? pitch : width * 4);
								return b;
							}

							bitmap_ptr create_drawn_bitmap(uint32_t width, uint32_t height,
							                               const std::function<void(context&)>& draw) override
							{
								auto px = std::make_shared<pixmap>(width, height, alpha::premultiplied);
								std::unique_ptr<context> c = new_context({});

								c->set_target(px.get());
								c->begin_draw();
								draw(*c);
								c->end_draw();
								c->set_target(nullptr);

								return px;
							}

							effect_ptr create_effect(effect::kind k) override { return cpu::create_effect(k); }

							bitmap_ptr create_bitmap(ID3D11Texture2D*, const bitmap_options&) override { return nullptr; }

							std::shared_ptr<image> record(const std::function<void(context&)>& draw) override { return cpu::record(draw); }

						private:
							pixmap_ptr new_layer(uint32_t width, uint32_t height);
							// over what is below it; the layer is no longer in m_layers
							void blend_layer(layer_entry& e);

							pixmap* target() const { return m_layers.empty() ? m_target : m_layers.back().px.get(); }

							void update_clip()
							{
								m_clip = rect::infinite();
								const size_t below = m_layers.empty() ? 0 : m_layers.back().clips;
								for(size_t i = 0; i < m_clips.size(); ++i)
								{
									if(m_clips[i].layer) continue;

									// the clips around a layer cover part of a pixel once, when the layer is blended
									rect area = m_clips[i].area;
									if(i < below) area = raster::to_rect(raster::outward(area));

									m_clip.left = std::max(m_clip.left, area.left);
									m_clip.top = std::max(m_clip.top, area.top);
									m_clip.right = std::min(m_clip.right, area.right);
									m_clip.bottom = std::min(m_clip.bottom, area.bottom);
								}
							}

							// the target within the clip, in whole pixels
							raster::area clip_area() const
							{
								const pixmap* t = target();
								if(!t) return {};

								raster::area a = {0, 0, static_cast<int>(t->width()), static_cast<int>(t->height())};
								a.left = std::max(a.left, static_cast<int>(std::floor(std::max(m_clip.left, -1e9f))));
								a.top = std::max(a.top, static_cast<int>(std::floor(std::max(m_clip.top, -1e9f))));
								a.right = std::min(a.right, static_cast<int>(std::ceil(std::min(m_clip.right, 1e9f))));
								a.bottom = std::min(a.bottom, static_cast<int>(std::ceil(std::min(m_clip.bottom, 1e9f))));

								if(a.right < a.left) a.right = a.left;
								if(a.bottom < a.top) a.bottom = a.top;
								return a;
							}

							// device pixels to the paint's space
							matrix paint_matrix(const paint& p) const
							{
								matrix to_user = m_transform;
								if(!to_user.invert()) to_user = {};

								matrix to_paint = p.transform;
								if(!to_paint.invert()) to_paint = {};

								return to_user * to_paint;
							}

							// A row of pixels from x0 to x1, within a, shaded and blended; alpha is the row's coverage, null for whole.
							void blend_segment(const raster::area& a, int x0, int x1, int y, const uint8_t* alpha, const shader& sh,
							                   bool whole)
							{
								if(y < a.top || y >= a.bottom) return;

								const int from = std::max(x0, a.left);
								const int to = std::min(x1, a.right);
								if(to <= from) return;

								const int n = to - from;
								uint32_t* dst = target()->row(y) + from;
								if(alpha) alpha += from - x0;

								const float cy = span_cover(y + 0.5f, m_clip.top, m_clip.bottom);
								const bool open = cy >= 1 && m_clip.left <= from && m_clip.right >= to;
								const bool plain = open && !whole && m_blend == primitive_blend::source_over;

								if(plain && sh.solid())
								{
									blend_solid(dst, n, sh.color(), alpha);
									return;
								}

								m_colors.resize(n);
								sh.row(from, y, n, m_colors.data());

								if(plain)
								{
									blend_over(dst, n, m_colors.data(), alpha);
									return;
								}

								m_cover.resize(n);
								for(int i = 0; i < n; ++i)
								{
									float c = alpha ? alpha[i] * (1.0f / 255) : 1;
									if(whole) c = c > 0 ? 1 : 0;

									m_cover[i] = open ? c : c * cy * span_cover(from + i + 0.5f, m_clip.left, m_clip.right);
								}

								blend_row(dst, n, m_colors.data(), m_cover.data(), m_blend);
							}

							void fill_lines(const paint& p, fill_rule rule, bool whole = false)
							{
								if(target()) fill_lines(shader(p, p.kind == paint::solid ? matrix{} : paint_matrix(p)), rule, whole);
							}

							void fill_lines(const shader& sh, fill_rule rule, bool whole)
							{
								const raster::area a = clip_area();
								m_coverage.clear();
								raster::fill(m_lines, rule, a, m_coverage);

								for(const raster::span& sp : m_coverage.spans)
								{
									touch({sp.left, sp.top, sp.right, sp.bottom});
									for(int y = sp.top; y < sp.bottom; ++y)
										blend_segment(a, sp.left, sp.right, y, nullptr, sh, whole);
								}

								for(const raster::strip& st : m_coverage.strips)
								{
									touch({st.x, st.y, st.x + st.w, st.y + raster::k_rows});
									for(int r = 0; r < raster::k_rows; ++r)
										blend_segment(a, st.x, st.x + st.w, st.y + r, &m_coverage.alpha[st.alpha + size_t(r) * st.w], sh,
										              whole);
								}
							}

							// a layer knows where it was drawn to
							void touch(const raster::area& a)
							{
								if(!m_layers.empty()) m_layers.back().touched = raster::united(m_layers.back().touched, a);
							}

							// px drawn through to_user, within area of the user space, then the current transform
							void draw_pixels(const pixmap& px, const matrix& to_user, const rect& area, float opacity, interpolation filter,
							                 composite mode);

							// g's coverage at its own place plus x, y
							void draw_mask(const glyph_mask& g, int x, int y, const shader& sh);

							// each glyph's pen position, in m_glyph_at
							void glyph_positions(point origin, const glyph_run& run)
							{
								m_glyph_at.resize(run.count);

								const bool rtl = (run.bidi_level & 1) != 0;
								float pen = 0;
								for(uint32_t i = 0; i < run.count; ++i)
								{
									const float advance = run.advances ? run.advances[i] : 0;
									float x = rtl ? origin.x - pen - advance : origin.x + pen;
									float y = origin.y;
									if(run.offsets)
									{
										x += rtl ? -run.offsets[i].advance : run.offsets[i].advance;
										y -= run.offsets[i].ascender;
									}

									pen += advance;
									m_glyph_at[i] = {x, y};
								}
							}

							pixmap* m_target = nullptr;
							bool m_drawing = false;
							point m_origin;
							std::function<void()> m_ended;
							// the transform as set, and with the origin taken off
							matrix m_user;
							matrix m_transform;
							primitive_blend m_blend = primitive_blend::source_over;
							text_antialias m_text_antialias = text_antialias::standard;

							std::vector<clip_entry> m_clips;
							rect m_clip = rect::infinite();
							std::vector<layer_entry> m_layers;
							// transparent ones for the next layers
							std::vector<pixmap_ptr> m_spare;

							std::vector<raster::line> m_lines;
							raster::coverage m_coverage;
							std::vector<float> m_cover;
							std::vector<rgba> m_colors;

							glyph_cache m_glyphs;
							std::vector<point> m_glyph_at;
					};

					void cpu_context::draw_pixels(const pixmap& px, const matrix& to_user, const rect& area, float opacity,
					                              interpolation filter, composite mode)
					{
						pixmap* t = target();
						if(!t) return;

						matrix to_pixels = to_user * m_transform;
						if(!to_pixels.invert()) return;

						// the unbounded modes change the whole clip, clearing what the image doesn't cover
						const bool unbounded = mode == composite::source_in || mode == composite::destination_in ||
						                       mode == composite::source_out || mode == composite::destination_atop ||
						                       mode == composite::source_copy;

						m_lines.clear();
						fill_rule rule = fill_rule::nonzero;
						if(!raster::flatten(path::from_rect(area), m_transform, m_lines, rule)) return;

						// the image's own pixels are blended as they are, others through a paint
						int dx = 0;
						int dy = 0;
						const bool over = mode == composite::source_over && px.alpha_mode() == alpha::premultiplied;
						const bool moved = whole_move(to_pixels, dx, dy);
						const interpolation sampling = filter == interpolation::nearest ? filter : interpolation::linear;

						if(over && !moved)
						{
							fill_lines(shader(px, to_pixels, sampling, opacity), rule, false);
							return;
						}

						m_coverage.clear();
						raster::area a = clip_area();
						if(!unbounded) a = intersect(a, raster::outward(m_transform.bounds(area)));
						if(is_empty(a)) return;

						touch(a);
						raster::fill(m_lines, rule, a, m_coverage);

						std::vector<float> inside(size_t(a.right - a.left) * (a.bottom - a.top), 0.0f);
						const auto at = [&](int x, int y) -> float&
						{
							return inside[size_t(y - a.top) * (a.right - a.left) + (x - a.left)];
						};

						for(const raster::span& sp : m_coverage.spans)
						{
							const int from = std::max(sp.left, a.left);
							const int to = std::min(sp.right, a.right);
							for(int y = sp.top; y < sp.bottom && to > from; ++y)
								std::fill_n(&at(from, y), to - from, 1.0f);
						}

						for(const raster::strip& st : m_coverage.strips)
						{
							for(int r = 0; r < raster::k_rows; ++r)
							{
								const int y = st.y + r;
								if(y < a.top || y >= a.bottom) continue;

								for(int c = 0; c < st.w; ++c)
								{
									const int x = st.x + c;
									if(x >= a.left && x < a.right) at(x, y) = m_coverage.alpha[st.alpha + size_t(r) * st.w + c] / 255.0f;
								}
							}
						}

						const int n = a.right - a.left;
						std::vector<float> columns(n);
						for(int i = 0; i < n; ++i)
							columns[i] = span_cover(a.left + i + 0.5f, m_clip.left, m_clip.right);

						const bool own = over && m_blend == primitive_blend::source_over && a.left + dx >= 0 && a.top + dy >= 0 &&
						                 a.right + dx <= static_cast<int>(px.width()) && a.bottom + dy <= static_cast<int>(px.height());

						std::vector<rgba> row(n);
						m_cover.resize(n);
						for(int y = a.top; y < a.bottom; ++y)
						{
							const float cy = span_cover(y + 0.5f, m_clip.top, m_clip.bottom);
							const float* covered = &at(a.left, y);

							for(int i = 0; i < n; ++i)
								m_cover[i] = covered[i] * cy * columns[i];

							if(own)
							{
								for(int i = 0; i < n; ++i)
									m_cover[i] *= opacity;

								blend_pixels(t->row(y) + a.left, n, px.row(y + dy) + a.left + dx, m_cover.data());
								continue;
							}

							px.sample_row(to_pixels, a.left, y, n, sampling, m_cover.data(), row.data());
							for(int i = 0; i < n && opacity < 1; ++i)
								row[i] = {row[i].r * opacity, row[i].g * opacity, row[i].b * opacity, row[i].a * opacity};

							uint32_t* dst = t->row(y) + a.left;
							if(mode == composite::source_over)
							{
								blend_row(dst, n, row.data(), m_cover.data(), m_blend);
								continue;
							}

							for(int x = 0; x < n; ++x)
							{
								const float c = m_cover[x];
								row[x] = {row[x].r * c, row[x].g * c, row[x].b * c, row[x].a * c};
							}

							if(unbounded)
							{
								composite_row(dst, n, row.data(), mode);
							}
							else
							{
								// a bounded mode leaves what the image doesn't cover
								for(int x = 0; x < n; ++x)
								{
									if(at(a.left + x, y) <= 0) continue;

									composite_row(dst + x, 1, &row[x], mode);
								}
							}
						}
					}

					void cpu_context::draw_mask(const glyph_mask& g, int ox, int oy, const shader& sh)
					{
						pixmap* t = target();
						if(!t || !g.width) return;

						const gpu_backend::text_params& tp = gpu_backend::system_text_params();
						const float* curve = tp.gamma_curve;
						const raster::area a = clip_area();
						const raster::area drawn = intersect(a, {ox + g.x, oy + g.y, ox + g.x + g.width, oy + g.y + g.height});
						if(is_empty(drawn)) return;

						touch(drawn);
						const float base_contrast = g.cleartype ? tp.cleartype_contrast : tp.grayscale_contrast;

						// Direct2D's text blending, as the GPU backend's shader does it
						const auto enhance = [](float v, float contrast)
						{
							return v * (contrast + 1) / (v * contrast + 1);
						};
						const auto gamma = [&](float v, float f)
						{
							return v + v * (1 - v) * ((curve[0] * f + curve[1]) * v + curve[2] * f + curve[3]);
						};

						for(int y = 0; y < g.height; ++y)
						{
							const int py = oy + g.y + y;
							if(py < a.top || py >= a.bottom) continue;

							const float cy = span_cover(py + 0.5f, m_clip.top, m_clip.bottom);
							uint32_t* dst = t->row(py);

							for(int x = 0; x < g.width; ++x)
							{
								const int px = ox + g.x + x;
								if(px < a.left || px >= a.right) continue;

								rgba paint_at;
								sh.row(px, py, 1, &paint_at);
								if(paint_at.a <= 0) continue;

								// the paint's straight colour drives the contrast and the gamma curve
								const rgba c = {paint_at.r / paint_at.a, paint_at.g / paint_at.a, paint_at.b / paint_at.a, paint_at.a};
								const float luma = 0.30f * c.r + 0.59f * c.g + 0.11f * c.b;
								const float contrast = base_contrast * std::clamp(3 - 4 * luma, 0.0f, 1.0f);
								const float clip = cy * span_cover(px + 0.5f, m_clip.left, m_clip.right);

								if(!g.cleartype)
								{
									const float v = g.alpha[size_t(y) * g.width + x] / 255.0f;
									if(v <= 0) continue;

									const float intensity = 0.25f * c.r + 0.5f * c.g + 0.25f * c.b;
									const float k = gamma(enhance(v, contrast), intensity) * c.a * clip;
									const rgba s = {c.r * k, c.g * k, c.b * k, k};
									const float whole = 1; // the clip is in k
									blend_row(&dst[px], 1, &s, &whole, primitive_blend::source_over);
									continue;
								}

								// ClearType covers red, green and blue apart
								const uint8_t* v = &g.alpha[(size_t(y) * g.width + x) * 3];
								const float wr = gamma(enhance(v[0] / 255.0f, contrast), c.r) * c.a * clip;
								const float wg = gamma(enhance(v[1] / 255.0f, contrast), c.g) * c.a * clip;
								const float wb = gamma(enhance(v[2] / 255.0f, contrast), c.b) * c.a * clip;
								const float wa = (wr + wg + wb) / 3;

								const rgba d = unpack(dst[px]);
								const rgba out = {c.r * wr + d.r * (1 - wr), c.g * wg + d.g * (1 - wg), c.b * wb + d.b * (1 - wb),
								                  wa + d.a * (1 - wa)};
								dst[px] = pack(out);
							}
						}
					}

					void cpu_context::draw_glyphs(point origin, const glyph_run& run, const paint& p, const color& solid)
					{
						if(!run.count || !run.face || !target()) return;

						const matrix& m = m_transform;
						const float scale = std::sqrt(std::abs(m.m11 * m.m22 - m.m12 * m.m21));
						const bool large = run.em * scale > k_max_glyph_em;

						if(run.color)
						{
							const auto layer = [&](const glyph_run& part, point at, const color* own)
							{
								const color c = own ? color{own->r, own->g, own->b, own->a * solid.a} : solid;
								draw_glyphs(at, part, own ? paint::of(c) : p, c);
							};

							if(color_layers(run, origin, layer)) return;
						}

						if(large || m_text_antialias == text_antialias::standard)
						{
							if(std::optional<path> outline = glyph_outline(run, origin)) fill_path(*outline, p);
							return;
						}

						const shader sh(p, paint_matrix(p));

						// scaled and moved only: a cached mask per glyph, placed as Direct2D places it
						if(m.m12 == 0 && m.m21 == 0 && m.m11 > 0 && m.m22 > 0)
						{
							glyph_positions(origin, run);
							const glyph_grid grid = glyph_grid_of(m_text_antialias, run.face, run.em, m.m11, m.m22);

							for(uint32_t i = 0; i < run.count; ++i)
							{
								const point at = m_glyph_at[i];
								const glyph_spot spot = spot_of(grid, {at.x * m.m11 + m.dx, at.y * m.m22 + m.dy});

								glyph_cache::key k;
								k.face = run.face;
								k.em = run.em;
								k.sx = m.m11;
								k.sy = m.m22;
								k.glyph = run.glyphs[i];
								k.phase_x = spot.phase_x;
								k.phase_y = spot.phase_y;
								k.mode = m_text_antialias;

								const glyph_mask* g = m_glyphs.get(k);
								if(g) draw_mask(*g, spot.x, spot.y, sh);
							}

							return;
						}

						const raster::area shown = clip_area();
						glyph_mask g;
						if(glyph_coverage(run, origin, m, m_text_antialias, g, &shown)) draw_mask(g, 0, 0, sh);
					}

					void cpu_context::draw_box_shadow(const box_shadow& s)
					{
						pixmap* t = target();
						if(!t || s.c.a <= 0) return;

						// the blur is worked out in the shadow's own space, so that space must not stretch it
						const matrix& m = m_transform;
						const float sx = std::hypot(m.m11, m.m12);
						const float sy = std::hypot(m.m21, m.m22);
						const bool uniform =
							sx > 0 && std::abs(sx - sy) <= 1e-3f * sx && std::abs(m.m11 * m.m21 + m.m12 * m.m22) <= 1e-3f * sx * sy;
						if(!uniform) return draw_shadow_effect(*this, s, raster::to_rect(clip_area()));

						matrix to_local = m;
						if(!to_local.invert()) return;

						const rect& shape = s.shape.r;
						const float margin = 3 * s.sigma + 1;
						const rect outside = {shape.left - margin, shape.top - margin, shape.right + margin, shape.bottom + margin};
						const rect area = m.bounds(s.inset ? s.box.r : outside);

						const raster::area c = clip_area();
						const int x0 = std::max(c.left, static_cast<int>(std::floor(area.left)));
						const int y0 = std::max(c.top, static_cast<int>(std::floor(area.top)));
						const int x1 = std::min(c.right, static_cast<int>(std::ceil(area.right)));
						const int y1 = std::min(c.bottom, static_cast<int>(std::ceil(area.bottom)));

						if(x1 > x0 && y1 > y0) touch({x0, y0, x1, y1});

						const rgba col = premultiplied(s.c, 1);
						const float pixel = 1 / sx;

						for(int y = y0; y < y1; ++y)
						{
							const float cy = span_cover(y + 0.5f, m_clip.top, m_clip.bottom);
							for(int x = x0; x < x1; ++x)
							{
								const point p = to_local.apply({x + 0.5f, y + 0.5f});
								const float in_box = box_cover(s.box, p, pixel);

								float v = s.sigma < 0.25f ? box_cover(s.shape, p, pixel) : blurred_box(p, s.shape, s.sigma);
								v = s.inset ? (1 - v) * in_box : v * (1 - in_box);

								const float cover = v * cy * span_cover(x + 0.5f, m_clip.left, m_clip.right);
								if(cover > 0) blend_row(t->row(y) + x, 1, &col, &cover, m_blend);
							}
						}
					}

					void cpu_context::draw_gradient_mesh(const std::vector<coons_patch>& patches)
					{
						for(const coons_patch& patch : patches)
						{
							int nu = 1;
							int nv = 1;
							mesh_grid(patch, m_transform, nu, nv);

							for(int j = 0; j < nv; ++j)
								for(int i = 0; i < nu; ++i)
								{
									color c;
									const path cell = mesh_cell(patch, i, j, nu, nv, c);

									m_lines.clear();
									fill_rule rule = fill_rule::nonzero;
									if(!raster::flatten(cell, m_transform, m_lines, rule)) continue;

									fill_lines(paint::of(c), rule, true);
								}
						}
					}

					void cpu_context::push_layer(const layer& l)
					{
						const pixmap* below = target();
						if(!below) return;

						layer_entry e;
						e.px = new_layer(below->width(), below->height());
						e.below = const_cast<pixmap*>(below);
						e.opacity = l.opacity;
						e.clip = m_clip;
						const bool content_set = l.content.left > -FLT_MAX;
						e.content = content_set ? m_transform.bounds(l.content) : rect::infinite();

						if(l.mask)
						{
							e.mask = *l.mask;
							e.has_mask = true;
							e.mask_aliased = l.mask_aliased;
							e.mask_to_device = l.mask_transform * m_transform;
						}
						else if(content_set && !m_transform.axis_aligned())
						{
							// turned content bounds clip as the rectangle does
							e.mask = path::from_rect(l.content);
							e.has_mask = true;
							e.mask_to_device = m_transform;
						}

						if(l.opacity_paint)
						{
							e.opacity_paint = std::make_shared<paint>(*l.opacity_paint);
							e.paint_to_device = m_transform;
						}

						if(l.from_background)
						{
							e.px->copy_pixels(*below);
							e.touched = {0, 0, static_cast<int>(below->width()), static_cast<int>(below->height())};
						}

						e.clips = m_clips.size();
						m_layers.push_back(std::move(e));
						update_clip();
					}

					void cpu_context::pop_layer()
					{
						if(m_layers.empty()) return;

						layer_entry e = std::move(m_layers.back());
						m_layers.pop_back();
						update_clip();
						blend_layer(e);

						for(int y = e.touched.top; y < e.touched.bottom; ++y)
							std::fill(e.px->row(y) + e.touched.left, e.px->row(y) + e.touched.right, 0);

						m_spare.push_back(std::move(e.px));
					}

					pixmap_ptr cpu_context::new_layer(uint32_t width, uint32_t height)
					{
						while(!m_spare.empty())
						{
							pixmap_ptr px = std::move(m_spare.back());
							m_spare.pop_back();
							if(px->width() == width && px->height() == height) return px;
						}

						return std::make_shared<pixmap>(width, height, alpha::premultiplied);
					}

					void cpu_context::blend_layer(layer_entry& e)
					{
						// where it can show
						pixmap& dst = *e.below;
						const rect shown = {std::max(e.content.left, e.clip.left), std::max(e.content.top, e.clip.top),
						                    std::min(e.content.right, e.clip.right), std::min(e.content.bottom, e.clip.bottom)};

						const raster::area whole = {0, 0, static_cast<int>(dst.width()), static_cast<int>(dst.height())};
						e.touched = intersect(e.touched, whole);
						const raster::area a = intersect(e.touched, raster::outward(shown));
						if(is_empty(a)) return;

						touch(a);

						const int w = a.right - a.left;
						const int h = a.bottom - a.top;

						// how much of each pixel the layer keeps: its bounds, its mask, its opacity paint
						std::vector<float> keep(size_t(w) * h);
						for(int x = 0; x < w; ++x)
							keep[x] = span_cover(a.left + x + 0.5f, shown.left, shown.right) * e.opacity;

						// the first row holds the columns' part until it gets its own
						for(int y = h - 1; y >= 0; --y)
						{
							const float cy = span_cover(a.top + y + 0.5f, shown.top, shown.bottom);
							for(int x = 0; x < w; ++x)
								keep[size_t(y) * w + x] = cy * keep[x];
						}

						if(e.has_mask)
						{
							std::vector<float> mask(keep.size(), 0.0f);

							m_lines.clear();
							fill_rule rule = fill_rule::nonzero;
							if(raster::flatten(e.mask, e.mask_to_device, m_lines, rule))
							{
								m_coverage.clear();
								raster::fill(m_lines, rule, a, m_coverage);

								// an aliased mask: a pixel is in when half of it is
								if(e.mask_aliased)
								{
									for(uint8_t& a : m_coverage.alpha)
										a = a >= 128 ? 255 : 0;
								}

								for(const raster::span& sp : m_coverage.spans)
								{
									const int from = std::max(sp.left, a.left);
									const int to = std::min(sp.right, a.right);
									for(int y = std::max(sp.top, a.top); y < std::min(sp.bottom, a.bottom) && to > from; ++y)
										std::fill_n(&mask[size_t(y - a.top) * w + (from - a.left)], to - from, 1.0f);
								}

								for(const raster::strip& st : m_coverage.strips)
								{
									for(int r = 0; r < raster::k_rows; ++r)
									{
										const int y = st.y + r - a.top;
										if(y < 0 || y >= h) continue;

										for(int c = 0; c < st.w; ++c)
										{
											const int x = st.x + c - a.left;
											if(x >= 0 && x < w)
												mask[size_t(y) * w + x] = m_coverage.alpha[st.alpha + size_t(r) * st.w + c] / 255.0f;
										}
									}
								}
							}

							for(size_t i = 0; i < keep.size(); ++i)
								keep[i] *= mask[i];
						}

						std::vector<rgba> alpha_row(w);
						std::unique_ptr<shader> opacity;
						if(e.opacity_paint)
						{
							matrix to_user = e.paint_to_device;
							if(!to_user.invert()) to_user = {};

							matrix to_paint = e.opacity_paint->transform;
							if(!to_paint.invert()) to_paint = {};

							opacity = std::make_unique<shader>(*e.opacity_paint, to_user * to_paint);
						}

						for(int y = 0; y < h; ++y)
						{
							if(opacity) opacity->row(a.left, a.top + y, w, alpha_row.data());

							float* k = &keep[size_t(y) * w];
							for(int x = 0; x < w && opacity; ++x)
								k[x] *= alpha_row[x].a;

							blend_pixels(dst.row(a.top + y) + a.left, w, e.px->row(a.top + y) + a.left, k);
						}
					}
				} // namespace

				std::unique_ptr<context> new_context(point origin, std::function<void()> ended)
				{
					auto c = std::make_unique<cpu_context>(origin, std::move(ended));
					c->set_transform({});
					return c;
				}
			} // namespace cpu
		} // namespace draw
	} // namespace display
} // namespace yurba
