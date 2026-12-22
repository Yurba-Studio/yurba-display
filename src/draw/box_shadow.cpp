#include "box_shadow.h"
#include <cmath>

namespace yurba
{
	namespace display
	{
		namespace draw
		{
			namespace
			{
				rect grown(const rect& r, float by)
				{
					return {r.left - by, r.top - by, r.right + by, r.bottom + by};
				}
			} // namespace

			rect reach_of(const box_shadow& s)
			{
				// 3 sigma and a pixel for antialiasing
				return grown(s.inset ? s.box.r : s.shape.r, std::ceil(s.sigma * 3) + 2);
			}

			shadow_outline outline_of(const box_shadow& s)
			{
				const rect area = reach_of(s);

				const path shape = path::from_rounded_box(s.shape);
				const path box = path::from_rounded_box(s.box);

				shadow_outline ret;
				ret.caster = s.inset ? path::from_group({path::from_rect(area), shape}, fill_rule::even_odd) : shape;
				ret.shown = s.inset ? box : path::from_group({path::from_rect(grown(area, 1)), box}, fill_rule::even_odd);

				return ret;
			}

			void draw_shadow_effect(context& c, const box_shadow& s, const rect& visible)
			{
				if(s.c.a <= 0) return;

				const shadow_outline outline = outline_of(s);
				const matrix m = c.transform();
				const matrix identity;

				layer clip;
				clip.mask = &outline.shown;

				if(s.sigma < 0.25f)
				{
					c.push_layer(clip);
					c.fill_path(outline.caster, paint::of(s.c));
					c.pop_layer();
					return;
				}

				const float scale = std::sqrt(std::abs(m.m11 * m.m22 - m.m12 * m.m21));
				const float sigma = s.sigma * scale;
				const float margin = std::ceil(sigma * 3) + 1;

				rect area = intersect(grown(m.bounds(reach_of(s)), margin), grown(visible, margin));
				area = {std::floor(area.left), std::floor(area.top), std::ceil(area.right), std::ceil(area.bottom)};

				const float max_size = static_cast<float>(device::get().max_bitmap_size());
				if(area.empty() || area.width() > max_size || area.height() > max_size) return;

				const auto draw_caster = [&](context& to)
				{
					to.set_transform(m * matrix::translation(-area.left, -area.top));
					to.fill_path(outline.caster, paint::of({0, 0, 0, 1}));
				};

				const bitmap_ptr caster =
					c.create_drawn_bitmap(static_cast<uint32_t>(area.width()), static_cast<uint32_t>(area.height()), draw_caster);
				const effect_ptr blurred = c.create_effect(effect::kind::shadow);
				if(!caster || !blurred) return;

				blurred->set_input(0, caster.get());
				blurred->set_blur(sigma);
				blurred->set_shadow_color(s.c);

				const point at = {area.left, area.top};

				c.push_layer(clip);
				c.set_transform(identity);
				c.draw_image(*blurred, &at);
				c.pop_layer();
				c.set_transform(m);
			}
		} // namespace draw
	} // namespace display
} // namespace yurba
