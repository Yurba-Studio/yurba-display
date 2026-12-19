#pragma once

#include <yurba/display/draw.h>

#include <dwrite_3.h>

#include <algorithm>
#include <cfloat>
#include <functional>
#include <vector>

namespace yurba
{
	namespace display
	{
		namespace draw
		{
			// Draws nothing; finds where a drawing reaches, so a recording knows its size.
			class bounds_context : public context
			{
				public:
					// maker makes the bitmaps and effects the drawing asks for; extent is an image's pixels in its own space
					bounds_context(context& maker, std::function<rect(image&)> extent) : m_maker(maker), m_extent(std::move(extent)) {}

					void begin_draw() override {}

					bool end_draw() override { return true; }

					void set_target(image*) override {}

					void flush() override {}

					uint64_t generation() const override { return 1; }

					void set_transform(const matrix& m) override { m_transform = m; }

					matrix transform() const override { return m_transform; }

					void set_primitive_blend(primitive_blend) override {}

					void set_text_antialias(text_antialias) override {}

					// a clear reaches as far as the clip; without one it sets no bounds
					void clear(const color&) override
					{
						if(m_clip.left > -FLT_MAX) add_device(m_clip);
					}

					void fill_rect(const rect& r, const paint&) override { add(r, 0); }

					void stroke_rect(const rect& r, const paint&, float width, const stroke*) override { add(r, width); }

					void fill_path(const path& s, const paint&) override { add_device(s.bounds(m_transform)); }

					void stroke_path(const path& s, const paint&, float width, const stroke* style) override
					{
						add_device(s.bounds(m_transform, width, style));
					}

					void fill_rounded_rect(const rect& r, float, float, const paint&) override { add(r, 0); }

					void stroke_rounded_rect(const rect& r, float, float, const paint&, float width, const stroke*) override
					{
						add(r, width);
					}

					void draw_line(point from, point to, const paint&, float width, const stroke*) override
					{
						add({std::min(from.x, to.x), std::min(from.y, to.y), std::max(from.x, to.x), std::max(from.y, to.y)}, width);
					}

					void fill_ellipse(point c, float rx, float ry, const paint&) override
					{
						add({c.x - rx, c.y - ry, c.x + rx, c.y + ry}, 0);
					}

					void stroke_ellipse(point c, float rx, float ry, const paint&, float width, const stroke*) override
					{
						add({c.x - rx, c.y - ry, c.x + rx, c.y + ry}, width);
					}

					void draw_gradient_mesh(const std::vector<coons_patch>& patches) override
					{
						for(const coons_patch& p : patches)
							for(const point& v : p.p)
								add({v.x, v.y, v.x, v.y}, 1);
					}

					bool draw_box_shadow(const box_shadow& s) override
					{
						const float margin = 3 * s.sigma + 1;
						const rect& r = s.inset ? s.box.r : s.shape.r;
						add({r.left - margin, r.top - margin, r.right + margin, r.bottom + margin}, 0);
						return true;
					}

					void draw_glyphs(point origin, const glyph_run& run, const paint&, const color&) override
					{
						float width = 0;
						for(uint32_t i = 0; i < run.count; ++i)
							width += run.advances ? run.advances[i] : run.em;

						// room for marks, italics and offsets
						const float left = run.bidi_level & 1 ? origin.x - width : origin.x;
						add({left - run.em, origin.y - run.em * 1.5f, left + width + run.em, origin.y + run.em}, 0);
					}

					void draw_text_layout(point origin, IDWriteTextLayout* layout, const paint&) override
					{
						DWRITE_OVERHANG_METRICS o{};
						if(!layout || FAILED(layout->GetOverhangMetrics(&o))) return;

						const float w = layout->GetMaxWidth();
						const float h = layout->GetMaxHeight();
						add({origin.x - o.left, origin.y - o.top, origin.x + w + o.right, origin.y + h + o.bottom}, 0);
					}

					void draw_bitmap(bitmap&, const rect& dst, float, interpolation, const rect*) override { add(dst, 0); }

					void draw_image(image& img, const point* offset, const rect* source, interpolation, composite) override
					{
						const rect own = m_extent(img);
						if(own.empty()) return;

						const point at = offset ? *offset : point{};
						rect area = {at.x + own.left, at.y + own.top, at.x + own.right, at.y + own.bottom};
						if(source)
						{
							area.left = std::max(area.left, at.x + source->left);
							area.top = std::max(area.top, at.y + source->top);
							area.right = std::min(area.right, at.x + source->right);
							area.bottom = std::min(area.bottom, at.y + source->bottom);
						}

						add(area, 0);
					}

					void push_clip(const rect& r, bool) override
					{
						m_clips.push_back(m_clip);
						clip_to(m_transform.bounds(r));
					}

					void pop_clip() override { pop(); }

					void push_layer(const layer& l) override
					{
						m_clips.push_back(m_clip);
						if(l.content.left > -FLT_MAX) clip_to(m_transform.bounds(l.content));
					}

					void pop_layer() override { pop(); }

					bitmap_ptr create_bitmap(uint32_t width, uint32_t height, const bitmap_options& o, const void* pixels,
					                         uint32_t pitch) override
					{
						return m_maker.create_bitmap(width, height, o, pixels, pitch);
					}

					bitmap_ptr create_drawn_bitmap(uint32_t width, uint32_t height, const std::function<void(context&)>& draw) override
					{
						return m_maker.create_drawn_bitmap(width, height, draw);
					}

					effect_ptr create_effect(effect::kind k) override { return m_maker.create_effect(k); }

					bitmap_ptr create_bitmap(ID3D11Texture2D* texture, const bitmap_options& o) override
					{
						return m_maker.create_bitmap(texture, o);
					}

					std::shared_ptr<image> record(const std::function<void(context&)>& draw) override { return m_maker.record(draw); }

					rect reached() const { return m_reached; }

				private:
					void add(const rect& r, float stroke_width)
					{
						const float h = stroke_width / 2;
						add_device(m_transform.bounds({r.left - h, r.top - h, r.right + h, r.bottom + h}));
					}

					void add_device(rect r)
					{
						// a pixel for the soft edge
						r = {std::max(r.left - 1, m_clip.left), std::max(r.top - 1, m_clip.top), std::min(r.right + 1, m_clip.right),
						     std::min(r.bottom + 1, m_clip.bottom)};
						if(r.empty()) return;

						m_reached = m_reached.empty() ? r
						                              : rect{std::min(m_reached.left, r.left), std::min(m_reached.top, r.top),
						                                     std::max(m_reached.right, r.right), std::max(m_reached.bottom, r.bottom)};
					}

					void clip_to(const rect& r)
					{
						m_clip = {std::max(m_clip.left, r.left), std::max(m_clip.top, r.top), std::min(m_clip.right, r.right),
						          std::min(m_clip.bottom, r.bottom)};
					}

					void pop()
					{
						if(m_clips.empty()) return;

						m_clip = m_clips.back();
						m_clips.pop_back();
					}

					context& m_maker;
					std::function<rect(image&)> m_extent;
					matrix m_transform;
					rect m_clip = rect::infinite();
					std::vector<rect> m_clips;
					rect m_reached;
			};
		} // namespace draw
	} // namespace display
} // namespace yurba
