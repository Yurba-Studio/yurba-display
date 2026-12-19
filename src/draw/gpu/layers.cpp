#include "context.h"

#include <algorithm>
#include <cfloat>
#include <cmath>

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
					rect to_rect(const raster::area& a)
					{
						if(is_empty(a)) return {};

						return {static_cast<float>(a.left), static_cast<float>(a.top), static_cast<float>(a.right),
						        static_cast<float>(a.bottom)};
					}

					// the whole pixels the lines reach
					raster::area bounds_of(const std::vector<raster::line>& lines)
					{
						float left = FLT_MAX;
						float top = FLT_MAX;
						float right = -FLT_MAX;
						float bottom = -FLT_MAX;
						for(const raster::line& l : lines)
						{
							left = std::min({left, l.x0, l.x1});
							top = std::min({top, l.y0, l.y1});
							right = std::max({right, l.x0, l.x1});
							bottom = std::max({bottom, l.y0, l.y1});
						}

						if(lines.empty()) return {};

						const auto whole = [](float v)
						{
							return static_cast<int>(std::clamp(v, -k_far, k_far));
						};
						return {whole(std::floor(left)), whole(std::floor(top)), whole(std::ceil(right)), whole(std::ceil(bottom))};
					}

					bool is_infinite(const rect& r)
					{
						return r.left <= -k_far && r.top <= -k_far && r.right >= k_far && r.bottom >= k_far;
					}
				} // namespace

				void gpu_context::push_layer(const layer& l)
				{
					// a layer that can't be made draws its content straight onto the target
					layer_entry e;
					if(!gpu_layer(l, e))
					{
						e = {};
						refused("push_layer");
					}

					m_layer_stack.push_back(std::move(e));
				}

				void gpu_context::pop_layer()
				{
					if(m_layer_stack.empty()) return;

					layer_entry e = std::move(m_layer_stack.back());
					m_layer_stack.pop_back();
					if(!e.texture) return;

					if(e.opacity_paint) apply_opacity_paint(e);

					// the layer's own drawing first, then the target under it again
					flush_gpu();

					gpu_texture* own = e.texture.get();
					std::erase_if(m_clips, [own](const clip& c) { return c.target == own; });
					m_target = e.parent;

					composite_layer(e);

					// free once the composite above is drawn
					m_spent_layers.push_back(std::move(e.texture));
				}

				// the content's alpha times the paint, in the space the layer was pushed in
				void gpu_context::apply_opacity_paint(const layer_entry& e)
				{
					if(is_empty(e.area)) return;

					matrix back = e.transform;
					if(!back.invert()) return;

					// the layer's pixels as a shape in that space
					const rect r = to_rect(e.area);
					const point corners[4] = {back.apply({r.left, r.top}), back.apply({r.right, r.top}), back.apply({r.right, r.bottom}),
					                          back.apply({r.left, r.bottom})};
					path shape;
					shape.move_to(corners[0]);
					shape.line_to(corners[1]);
					shape.line_to(corners[2]);
					shape.line_to(corners[3]);
					shape.close();

					const matrix now = m_transform;
					m_transform = e.transform;
					m_run_blend = blending::mask;
					if(!paint_ok(*e.opacity_paint) || !path_cover(shape, *e.opacity_paint, 0, nullptr)) refused("opacity paint");
					m_run_blend = blending::over;
					m_transform = now;
				}

				// e set up and the layer's texture made the target; false, with nothing changed, when it can't be made
				bool gpu_context::gpu_layer(const layer& l, layer_entry& e)
				{
					if(!usable()) return false;

					raster::area area = clip_area();
					const bool content_set = !is_infinite(l.content);
					const bool turned = !m_transform.axis_aligned();
					if(content_set && turned && !l.mask)
					{
						// turned content bounds clip as the rectangle does
						const path bounds = path::from_rect(l.content);
						if(!raster::flatten(bounds, m_transform, e.mask, e.rule)) return false;

						e.masked = true;
						area = intersect(area, bounds_of(e.mask));
					}
					else if(content_set)
					{
						// Direct2D keeps the content to the bounds of its rectangle, on whole pixels
						const rect d = m_transform.bounds(l.content);
						const raster::area content = {static_cast<int>(std::lround(std::max(d.left, -k_far))),
						                              static_cast<int>(std::lround(std::max(d.top, -k_far))),
						                              static_cast<int>(std::lround(std::min(d.right, k_far))),
						                              static_cast<int>(std::lround(std::min(d.bottom, k_far)))};
						area = intersect(area, content);
					}

					if(l.mask)
					{
						if(!raster::flatten(*l.mask, l.mask_transform * m_transform, e.mask, e.rule)) return false;

						e.masked = true;
						e.aliased = l.mask_aliased;
						area = intersect(area, bounds_of(e.mask));
					}

					// the layers before it are free once the batch that composited them is drawn
					flush_gpu();
					e.texture = layer_texture(m_target->width(), m_target->height());
					if(!e.texture) return false;

					e.area = area;
					e.opacity = l.opacity;
					e.transform = m_transform;
					const bool solid_opacity = l.opacity_paint && l.opacity_paint->kind == paint::solid;
					if(solid_opacity) e.opacity *= l.opacity_paint->c.a * l.opacity_paint->opacity;
					if(l.opacity_paint && !solid_opacity) e.opacity_paint = std::make_shared<paint>(*l.opacity_paint);

					e.parent = m_target;
					m_target = e.texture;

					const rect r = to_rect(area);
					clip own;
					own.area = r;
					own.target = m_target.get();
					m_clips.push_back(own);
					if(r.empty()) return true;

					if(l.from_background)
					{
						texture_quad(e.parent.get(), r, true);
						return true;
					}

					instance& i = add(nullptr, false, true);
					set_rect(i, r);
					set_identity(i);
					i.s[1] = static_cast<float>(k_path | k_path_span);
					return true;
				}

				texture_ptr gpu_context::layer_texture(uint32_t width, uint32_t height)
				{
					draw::device_lock lock;
					std::shared_ptr<backend> b = current(m_api, m_generation);
					return b ? b->take(width, height) : nullptr;
				}

				void gpu_context::composite_layer(const layer_entry& e)
				{
					const raster::area area = intersect(e.area, clip_area());
					if(is_empty(area) || e.opacity <= 0) return;

					if(!e.masked)
					{
						instance& i = texture_quad(e.texture.get(), to_rect(area), false);
						i.color[3] = e.opacity;
						return;
					}

					m_cover.clear();
					raster::fill(e.mask, e.rule, area, m_cover);

					// an aliased mask: a pixel is in when half of it is
					if(e.aliased)
					{
						for(uint8_t& a : m_cover.alpha)
							a = a >= 128 ? 255 : 0;
					}

					for(const raster::span& sp : m_cover.spans)
					{
						const rect r = {static_cast<float>(sp.left), static_cast<float>(sp.top), static_cast<float>(sp.right),
						                static_cast<float>(sp.bottom)};

						instance& i = texture_quad(e.texture.get(), r, false);
						i.color[3] = e.opacity;
					}

					const float w = static_cast<float>(e.texture->width());
					const float h = static_cast<float>(e.texture->height());
					for(const raster::strip& st : m_cover.strips)
					{
						for(int x = 0; x < st.w; x += k_strip_width)
						{
							instance& i = add_strip(st, x, std::min<int>(st.w - x, k_strip_width), e.texture.get());
							i.p0[0] = i.rect[0] / w;
							i.p0[1] = i.rect[1] / h;
							i.p0[2] = i.rect[2] / w;
							i.p0[3] = i.rect[3] / h;
							i.color[3] = e.opacity;
							i.s[1] = static_cast<float>(k_path | k_paint_bitmap);
						}
					}
				}

				instance& gpu_context::texture_quad(gpu_texture* t, const rect& r, bool copy)
				{
					const float w = static_cast<float>(t->width());
					const float h = static_cast<float>(t->height());

					instance& i = add(t, true, copy);
					set_rect(i, r);
					set_identity(i);
					i.p0[0] = r.left / w;
					i.p0[1] = r.top / h;
					i.p0[2] = r.right / w;
					i.p0[3] = r.bottom / h;
					i.color[3] = 1;
					i.s[1] = static_cast<float>(k_path | k_path_span | k_paint_bitmap);
					return i;
				}
			} // namespace gpu_backend
		} // namespace draw
	} // namespace display
} // namespace yurba
