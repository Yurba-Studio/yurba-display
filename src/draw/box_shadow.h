#pragma once

#include <yurba/display/draw.h>
#include <algorithm>

namespace yurba
{
	namespace display
	{
		namespace draw
		{
			inline rect intersect(const rect& a, const rect& b)
			{
				return {std::max(a.left, b.left), std::max(a.top, b.top), std::min(a.right, b.right), std::min(a.bottom, b.bottom)};
			}

			struct shadow_outline
			{
					// what casts the shadow
					path caster;
					// where it shows: inside the box for an inset one, else outside of it
					path shown;
			};

			// all the shadow can cover
			rect reach_of(const box_shadow& s);
			shadow_outline outline_of(const box_shadow& s);

			// The shadow drawn with the shadow effect: for what a backend's own way doesn't cover, like a transform that stretches
			// the blur. visible: the target's part that shows, in its pixels.
			void draw_shadow_effect(context& c, const box_shadow& s, const rect& visible);
		} // namespace draw
	} // namespace display
} // namespace yurba
