#include "context.h"
#include "../glyphs.h"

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
				namespace
				{
					glyph_atlas::mode atlas_mode(text_antialias a)
					{
						if(a == text_antialias::cleartype) return glyph_atlas::mode::cleartype;
						if(a == text_antialias::aliased) return glyph_atlas::mode::aliased;

						return glyph_atlas::mode::grayscale;
					}
				} // namespace

				void gpu_context::draw_glyphs(point origin, const glyph_run& run, const paint& p, const color& solid)
				{
					if(usable() && run.color && run.face)
					{
						const auto layer = [&](const glyph_run& part, point at, const color* own)
						{
							const color c = own ? color{own->r, own->g, own->b, own->a * solid.a} : solid;
							draw_glyphs(at, part, own ? paint::of(c) : p, c);
						};
						if(color_layers(run, origin, layer)) return;
					}

					if(!usable() || !glyphs(origin, run, p)) refused("draw_glyphs");
				}

				void gpu_context::draw_text_layout(point origin, IDWriteTextLayout* layout, const paint& p)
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

				bool gpu_context::glyphs(point origin, const glyph_run& run, const paint& p)
				{
					if(!run.count) return true;

					if(!run.face)
					{
						m_why = "a run without a face";
						return false;
					}

					// large text and text with the target's antialiasing are filled from outlines
					const matrix& m = m_transform;
					const float scale = std::sqrt(std::abs(m.m11 * m.m22 - m.m12 * m.m21));
					const bool large = run.em * scale > k_max_glyph_em;
					if(large || m_text_antialias == text_antialias::standard)
					{
						std::optional<path> outline = glyph_outline(run, origin);
						if(!outline)
						{
							m_why = "a glyph without an outline";
							return false;
						}

						return paint_ok(p) && path_cover(*outline, p, 0, nullptr);
					}

					if(!paint_ok(p)) return false;

					// a pattern takes the texture the atlas would; the atlas places glyphs by their advances
					const bool scaled_only = m.m12 == 0 && m.m21 == 0 && m.m11 > 0 && m.m22 > 0;
					const bool atlas = scaled_only && p.kind != paint::pattern && run.advances;
					if(atlas && atlas_glyphs(origin, run, p)) return true;
					if(mask_glyphs(origin, run, p)) return true;

					std::optional<path> outline = glyph_outline(run, origin);
					return outline && path_cover(*outline, p, 0, nullptr);
				}

				// turned text: the run's coverage made for this transform, through the strip texture
				bool gpu_context::mask_glyphs(point origin, const glyph_run& run, const paint& p)
				{
					glyph_mask g;
					if(!glyph_coverage(run, origin, m_transform, m_text_antialias, g)) return false;

					matrix to_shape = m_transform;
					if(!to_shape.invert()) return true;

					const int bytes = g.cleartype ? 3 : 1;
					const int piece = k_strip_width / bytes;
					const uint32_t flags = k_glyph | k_glyph_strip | (g.cleartype ? k_glyph_cleartype : 0);
					const raster::area shown = clip_area();
					for(int y = 0; y < g.height; y += raster::k_rows)
						for(int x = 0; x < g.width; x += piece)
						{
							const int w = std::min(piece, g.width - x);
							const int rows = std::min(raster::k_rows, g.height - y);
							const int left = g.x + x;
							const int top = g.y + y;
							const bool outside =
								left >= shown.right || top >= shown.bottom || left + w <= shown.left || top + rows <= shown.top;
							if(outside) continue;

							const rect r = {static_cast<float>(left), static_cast<float>(top), static_cast<float>(left + w),
							                static_cast<float>(top + rows)};
							const uint8_t* from = &g.alpha[(size_t(y) * g.width + x) * bytes];
							instance& in = add_band(from, size_t(g.width) * bytes, w * bytes, rows, r, paint_texture(p).get());
							in.s[1] = static_cast<float>(flags | set_paint(in, p, &to_shape));
						}

					return true;
				}

				bool gpu_context::atlas_glyphs(point origin, const glyph_run& run, const paint& p)
				{
					const matrix& m = m_transform;
					const glyph_atlas::mode mode = atlas_mode(m_text_antialias);
					const glyph_grid grid = glyph_grid_of(m_text_antialias, run.face, run.em, m.m11, m.m22);

					m_glyph_keys.resize(run.count);
					m_glyph_pixels.resize(run.count);
					const bool rtl = (run.bidi_level & 1) != 0;
					float pen = 0;
					for(uint32_t i = 0; i < run.count; ++i)
					{
						const float advance = run.advances[i];
						float x = rtl ? origin.x - pen - advance : origin.x + pen;
						float y = origin.y;
						if(run.offsets)
						{
							x += rtl ? -run.offsets[i].advance : run.offsets[i].advance;
							y -= run.offsets[i].ascender;
						}
						pen += advance;

						glyph_atlas::key& k = m_glyph_keys[i];
						k.face = run.face;
						k.em = run.em;
						k.sx = m.m11;
						k.sy = m.m22;
						k.glyph = run.glyphs[i];
						k.m = mode;

						const glyph_spot spot = spot_of(grid, {x * m.m11 + m.dx, y * m.m22 + m.dy});
						m_glyph_pixels[i] = {spot.x, spot.y};
						k.phase_x = spot.phase_x;
						k.phase_y = spot.phase_y;
					}

					// another context may start the atlas over: the glyphs found stay in this texture
					texture_ptr texture;
					{
						draw::device_lock lock;
						std::shared_ptr<backend> b = current(m_api, m_generation);
						if(!b) return false;

						if(!b->atlas) b->atlas = std::make_shared<glyph_atlas>(*b);
						// a run larger than the atlas
						if(!b->atlas->find(m_glyph_keys, m_glyph_entries)) return false;

						texture = b->atlas->texture();
					}

					matrix to_shape = m;
					if(!to_shape.invert()) return true;

					const uint32_t flags = mode == glyph_atlas::mode::cleartype ? k_glyph | k_glyph_cleartype : k_glyph;
					for(uint32_t i = 0; i < run.count; ++i)
					{
						const glyph_atlas::entry& e = m_glyph_entries[i];
						if(!e.w) continue;

						instance& in = add(texture.get(), true, false);
						const float left = static_cast<float>(m_glyph_pixels[i].first + e.left);
						const float top = static_cast<float>(m_glyph_pixels[i].second + e.top);
						set_rect(in, {left, top, left + e.w, top + e.h});
						set_identity(in);
						in.box[0] = static_cast<float>(e.x);
						in.box[1] = static_cast<float>(e.y);
						in.s[1] = static_cast<float>(flags | set_paint(in, p, &to_shape));
					}

					return true;
				}
			} // namespace gpu_backend
		} // namespace draw
	} // namespace display
} // namespace yurba
