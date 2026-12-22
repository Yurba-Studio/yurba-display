#include "context.h"
#include "../box_shadow.h"
#include "../mesh.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace yurba
{
	namespace display
	{
		namespace draw
		{
			namespace gpu_backend
			{
				void gpu_context::stroke_rounded_rect(const rect& r, float rx, float ry, const paint& p, float width, const stroke* style)
				{
					if(!usable() || !paint_ok(p) ||
					   !(stroke_ok(style) ? shape(r, rx, ry, width, p) : path_cover(path::from_rounded_rect(r, rx, ry), p, width, style)))
						refused("stroke_rounded_rect");
				}

				void gpu_context::draw_line(point from, point to, const paint& p, float width, const stroke* style)
				{
					path line;
					line.move_to(from);
					line.line_to(to);
					if(!usable() || !paint_ok(p) || !path_cover(line, p, width, style)) refused("draw_line");
				}

				void gpu_context::stroke_ellipse(point center, float rx, float ry, const paint& p, float width, const stroke* style)
				{
					const rect r = {center.x - rx, center.y - ry, center.x + rx, center.y + ry};
					if(!usable() || !paint_ok(p) ||
					   !(stroke_ok(style) ? shape(r, rx, ry, width, p) : path_cover(path::from_ellipse(center, rx, ry), p, width, style)))
						refused("stroke_ellipse");
				}

				void gpu_context::draw_box_shadow(const box_shadow& s)
				{
					if(s.c.a <= 0) return;
					if(!usable()) return refused("draw_box_shadow");

					// the blur is worked out in the shadow's own space, so that space must not stretch it
					const matrix& m = m_transform;
					const float sx = std::hypot(m.m11, m.m12);
					const float sy = std::hypot(m.m21, m.m22);
					const bool uniform =
						sx > 0 && std::abs(sx - sy) <= 1e-3f * sx && std::abs(m.m11 * m.m21 + m.m12 * m.m22) <= 1e-3f * sx * sy;
					if(!uniform)
					{
						const raster::area a = clip_area();
						return draw_shadow_effect(*this, s, raster::to_rect(a));
					}

					const rect& shape = s.shape.r;
					const float margin = 3 * s.sigma + 1;
					const rect outside = {shape.left - margin, shape.top - margin, shape.right + margin, shape.bottom + margin};
					const rect area = s.inset ? s.box.r : outside;
					if(area.empty()) return;

					instance& i = add(nullptr, false, false);
					set_rect(i, area);
					set_transform(i);
					premultiplied(s.c, 1, i.color);
					i.s[1] = static_cast<float>(k_shadow | (s.inset ? k_shadow_inset : 0));
					i.s[2] = s.sigma;

					const auto put = [](const rounded_box& b, float* r, float* rx, float* ry)
					{
						r[0] = b.r.left;
						r[1] = b.r.top;
						r[2] = b.r.right;
						r[3] = b.r.bottom;

						for(int k = 0; k < 4; ++k)
						{
							rx[k] = b.radii[k].width;
							ry[k] = b.radii[k].height;
						}
					};

					put(s.shape, i.p0, i.pm, i.pt);
					put(s.box, i.box, i.box_rx, i.box_ry);
				}

				bool gpu_context::paint_ok(const paint& p)
				{
					if(p.kind == paint::pattern)
					{
						// other interpolations read as linear
						const texture_ptr t = paint_texture(p);
						if(!t) m_why = "a pattern without a texture";
						if(t && t == m_target) m_why = "the target as a pattern";

						return m_why == nullptr;
					}

					if(p.kind == paint::solid) return true;

					const uint32_t rows = (static_cast<uint32_t>(p.stops.size()) + k_row_stops - 1) / k_row_stops;
					const bool ramp_free = m_ramp_rows.count(stops_key(p.stops)) || m_ramp_used + rows <= k_ramp_rows;
					if(!ramp_free)
					{
						// the gradients drawn so far keep their rows until the batch is drawn
						flush_gpu();
						m_ramp_rows.clear();
						m_ramp_used = 0;
					}

					if(p.stops.empty()) m_why = "a gradient without stops";
					if(p.stops.size() > k_max_stops) m_why = "too many gradient stops";

					return m_why == nullptr;
				}

				void gpu_context::set_rect(instance& i, const rect& r)
				{
					i.rect[0] = r.left;
					i.rect[1] = r.top;
					i.rect[2] = r.right;
					i.rect[3] = r.bottom;
				}

				texture_ptr gpu_context::paint_texture(const paint& p) const
				{
					if(p.kind != paint::pattern || !p.pattern_bitmap) return nullptr;

					return texture_of(*p.pattern_bitmap);
				}

				bool gpu_context::shape(const rect& r, float rx, float ry, float stroke_width, const paint& p)
				{
					if(r.right < r.left || r.bottom < r.top || stroke_width < 0) return true;

					instance& i = add(paint_texture(p).get(), false, false);
					set_rect(i, r);
					set_transform(i);
					i.t[2] = rx > 0 && ry > 0 ? rx : 0;
					i.t[3] = rx > 0 && ry > 0 ? ry : 0;
					i.s[0] = stroke_width;
					uint32_t flags = stroke_width > 0 ? k_flag_stroke : 0;

					i.s[1] = static_cast<float>(flags | set_paint(i, p, nullptr));
					return true;
				}

				uint32_t gpu_context::set_paint(instance& i, const paint& p, const matrix* to_shape)
				{
					uint32_t flags = 0;
					if(p.kind == paint::solid)
					{
						premultiplied(p.c, p.opacity, i.color);
					}
					else if(p.kind == paint::pattern)
					{
						flags |= k_paint_bitmap | k_paint_pattern;
						flags |= static_cast<uint32_t>(p.extend_x) << 3;
						flags |= static_cast<uint32_t>(p.extend_y) << k_extend_y_shift;
						if(p.pattern_bitmap->alpha_mode() == alpha::ignore) flags |= k_alpha_ignore;
						if(p.pattern_bitmap->alpha_mode() == alpha::straight) flags |= k_alpha_straight;
						i.color[3] = p.opacity;
						i.p0[0] = p.filter == interpolation::nearest ? 1.0f : 0.0f;
						set_paint_matrix(i, p, to_shape);
					}
					else
					{
						flags |= p.kind == paint::linear ? k_paint_linear : k_paint_radial;
						flags |= static_cast<uint32_t>(p.spread) << 3;
						i.color[3] = p.opacity;
						i.s[2] = static_cast<float>(ramp_row(p.stops));
						i.s[3] = static_cast<float>(p.stops.size());

						set_paint_matrix(i, p, to_shape);
						if(p.kind == paint::linear)
						{
							i.p0[0] = p.start.x;
							i.p0[1] = p.start.y;
							i.p0[2] = p.end.x;
							i.p0[3] = p.end.y;
						}
						else
						{
							i.p0[0] = p.center.x;
							i.p0[1] = p.center.y;
							i.p0[2] = p.origin_offset.x;
							i.p0[3] = p.origin_offset.y;
							i.pt[2] = p.rx;
							i.pt[3] = p.ry;
						}
					}

					return flags;
				}

				// the shape's space to the paint's: the inverse of the paint transform
				void gpu_context::set_paint_matrix(instance& i, const paint& p, const matrix* to_shape)
				{
					matrix inv = p.transform;
					if(!inv.invert()) inv = {};
					if(to_shape) inv = *to_shape * inv;

					i.pm[0] = inv.m11;
					i.pm[1] = inv.m12;
					i.pm[2] = inv.m21;
					i.pm[3] = inv.m22;
					i.pt[0] = inv.dx;
					i.pt[1] = inv.dy;
				}

				void gpu_context::draw_gradient_mesh(const std::vector<coons_patch>& patches)
				{
					if(!usable())
					{
						refused("draw_gradient_mesh");
						return;
					}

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
								path_cover(cell, paint::of(c), 0, nullptr, true);
							}
					}
				}

				bool gpu_context::path_cover(const path& s, const paint& p, float width, const stroke* style, bool whole)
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

					if(width < 0) return true;

					m_lines.clear();
					fill_rule rule = fill_rule::nonzero;
					const bool made = width > 0 ? raster::widen(s, m_transform, width, &own, m_lines, rule)
					                            : raster::flatten(s, m_transform, m_lines, rule);

					// nothing to draw
					if(!made) return true;

					m_cover.clear();
					raster::fill(m_lines, rule, clip_area(), m_cover);

					matrix to_shape = m_transform;
					if(!to_shape.invert()) return true;

					const texture_ptr texture = paint_texture(p);
					for(const raster::span& sp : m_cover.spans)
					{
						const rect r = {static_cast<float>(sp.left), static_cast<float>(sp.top), static_cast<float>(sp.right),
						                static_cast<float>(sp.bottom)};

						instance& i = add(texture.get(), false, false);
						set_rect(i, r);
						set_identity(i);
						i.s[1] = static_cast<float>(k_path | k_path_span | set_paint(i, p, &to_shape));
					}

					for(const raster::strip& st : m_cover.strips)
						for(int x = 0; x < st.w; x += k_strip_width)
						{
							instance& i = add_strip(st, x, std::min<int>(st.w - x, k_strip_width), texture.get());
							i.s[1] = static_cast<float>(k_path | (whole ? k_path_whole : 0) | set_paint(i, p, &to_shape));
						}

					return true;
				}

				raster::area gpu_context::clip_area() const
				{
					raster::area a = {0, 0, static_cast<int>(m_target->width()), static_cast<int>(m_target->height())};
					if(const rect* c = current_clip())
					{
						a.left = std::max(a.left, static_cast<int>(std::floor(std::max(c->left, -k_far))));
						a.top = std::max(a.top, static_cast<int>(std::floor(std::max(c->top, -k_far))));
						a.right = std::min(a.right, static_cast<int>(std::ceil(std::min(c->right, k_far))));
						a.bottom = std::min(a.bottom, static_cast<int>(std::ceil(std::min(c->bottom, k_far))));
					}

					return a;
				}

				instance& gpu_context::add_strip(const raster::strip& st, int x, int w, gpu_texture* texture)
				{
					const float left = static_cast<float>(st.x + x);
					const float top = static_cast<float>(st.y);
					const rect r = {left, top, left + w, top + raster::k_rows};
					return add_band(&m_cover.alpha[st.alpha + x], st.w, w, raster::k_rows, r, texture);
				}

				instance& gpu_context::add_band(const uint8_t* from, size_t stride, int bytes, int rows, const rect& r,
				                                gpu_texture* texture)
				{
					// room in the batch first: a flush starts the strip texture over
					if(m_batch.size() >= k_batch_limit) flush_gpu();

					if(m_strip_x + bytes > k_strip_width)
					{
						m_strip_x = 0;
						m_strip_y += raster::k_rows;
					}

					if(m_strip_y + raster::k_rows > k_strip_height) flush_gpu();

					const size_t used = size_t(m_strip_y + raster::k_rows) * k_strip_width;
					if(m_strip_pixels.size() < used) m_strip_pixels.resize(used);

					for(int row = 0; row < rows; ++row)
					{
						uint8_t* to = &m_strip_pixels[size_t(m_strip_y + row) * k_strip_width + m_strip_x];
						std::memcpy(to, from + row * stride, bytes);
					}

					instance& i = add(texture, true, false);
					set_rect(i, r);
					set_identity(i);
					// the paint uses p0
					i.box[0] = static_cast<float>(m_strip_x);
					i.box[1] = static_cast<float>(m_strip_y);
					i.s[1] = static_cast<float>(k_path);

					m_strip_x += bytes;
					return i;
				}

				bool gpu_context::bitmap_quad(bitmap& b, const rect& dst, float opacity, interpolation filter, const rect* source)
				{
					texture_ptr t = texture_of(b);
					// anisotropic and multi-sample linear read as linear
					const bool cubic = filter == interpolation::cubic || filter == interpolation::high_quality_cubic;
					if(!t) m_why = "a bitmap without a texture";
					if(t == m_target) m_why = "the target itself";
					if(m_why) return false;

					const float w = static_cast<float>(b.width());
					const float h = static_cast<float>(b.height());
					if(w <= 0 || h <= 0) return false;

					const rect s = source ? *source : rect{0, 0, w, h};
					if(cubic) return cubic_quad(b, t.get(), dst, s, opacity, filter == interpolation::high_quality_cubic);

					linear_quad(b, t.get(), dst, s, opacity, filter == interpolation::nearest);
					return true;
				}

				void gpu_context::linear_quad(bitmap& b, gpu_texture* t, const rect& dst, const rect& s, float opacity, bool nearest)
				{
					const float w = static_cast<float>(b.width());
					const float h = static_cast<float>(b.height());

					instance& i = add(t, nearest, false);
					set_rect(i, dst);
					set_transform(i);
					i.p0[0] = s.left / w;
					i.p0[1] = s.top / h;
					i.p0[2] = s.right / w;
					i.p0[3] = s.bottom / h;
					i.color[3] = opacity;

					uint32_t flags = k_paint_bitmap;
					if(b.alpha_mode() == alpha::ignore) flags |= k_alpha_ignore;
					if(b.alpha_mode() == alpha::straight) flags |= k_alpha_straight;
					i.s[1] = static_cast<float>(flags);
				}

				// Direct2D's cubic is Catmull-Rom; its high quality cubic stretches the kernel when making smaller
				bool gpu_context::cubic_quad(bitmap& b, gpu_texture* t, const rect& dst, const rect& s, float opacity, bool high_quality)
				{
					const matrix& m = m_transform;
					// turned or flipped: linear
					if(m.m12 != 0 || m.m21 != 0 || m.m11 <= 0 || m.m22 <= 0)
					{
						linear_quad(b, t, dst, s, opacity, false);
						return true;
					}

					const rect d = m.bounds(dst);
					if(d.empty() || s.empty()) return true;

					filter_runner::axis_map x;
					x.scale = (s.right - s.left) / (d.right - d.left);
					x.offset = s.left - d.left * x.scale;
					x.stretch = high_quality ? std::max(1.0f, x.scale) : 1.0f;

					filter_runner::axis_map y;
					y.scale = (s.bottom - s.top) / (d.bottom - d.top);
					y.offset = s.top - d.top * y.scale;
					y.stretch = high_quality ? std::max(1.0f, y.scale) : 1.0f;

					// much smaller: a kernel narrower than the step, some texels skipped
					x.stretch = std::min(x.stretch, k_max_stretch);
					y.stretch = std::min(y.stretch, k_max_stretch);

					const raster::area area = intersect(raster::outward(d), clip_area());
					if(is_empty(area)) return true;

					filtered in;
					in.texture = t->shared_from_this();
					in.area = intersect({0, 0, static_cast<int>(b.width()), static_cast<int>(b.height())}, raster::outward(s));
					in.mode = b.alpha_mode();

					// the source as drawn so far
					flush_gpu();

					filtered out;
					bool resampled = false;
					{
						draw::device_lock lock;
						std::shared_ptr<backend> be = current(m_api, m_generation);
						if(!be) return false;

						resampled = m_filters.resample(*be, in, x, y, area, out);
					}

					// too large for a pass: linear is better than nothing
					if(!resampled)
					{
						linear_quad(b, t, dst, s, opacity, false);
						return true;
					}

					// device pixel p reads texel p - (out.x, out.y)
					const float tw = static_cast<float>(out.texture->width());
					const float th = static_cast<float>(out.texture->height());

					instance& i = add(out.texture.get(), true, false);
					set_rect(i, dst);
					set_transform(i);
					i.p0[0] = (d.left - out.x) / tw;
					i.p0[1] = (d.top - out.y) / th;
					i.p0[2] = (d.right - out.x) / tw;
					i.p0[3] = (d.bottom - out.y) / th;
					i.color[3] = opacity;
					i.s[1] = static_cast<float>(k_paint_bitmap);
					return true;
				}

				uint32_t gpu_context::ramp_row(const std::vector<gradient_stop>& stops)
				{
					const std::string key = stops_key(stops);
					auto it = m_ramp_rows.find(key);
					if(it != m_ramp_rows.end()) return it->second;

					const uint32_t row = m_ramp_used;
					m_ramp_rows.emplace(key, row);

					std::vector<gradient_stop> sorted = stops;
					std::stable_sort(sorted.begin(), sorted.end(),
					                 [](const gradient_stop& a, const gradient_stop& b) { return a.offset < b.offset; });

					for(size_t first = 0; first < sorted.size(); first += k_row_stops)
					{
						std::vector<float> texels(k_ramp_width * 4);
						const size_t last = std::min(sorted.size(), first + k_row_stops);
						for(size_t k = first; k < last; ++k)
						{
							const gradient_stop& s = sorted[k];
							float* t = &texels[(k - first) * 8];
							t[0] = s.c.r;
							t[1] = s.c.g;
							t[2] = s.c.b;
							t[3] = s.c.a;
							t[4] = s.offset;
						}

						m_ramp_writes.emplace_back(m_ramp_used++, std::move(texels));
					}

					return row;
				}
			} // namespace gpu_backend
		} // namespace draw
	} // namespace display
} // namespace yurba
