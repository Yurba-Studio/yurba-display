#include <yurba/display/draw.h>
#include <algorithm>
#include <cfloat>

namespace yurba
{
	namespace display
	{
		namespace draw
		{
			rect rect::infinite()
			{
				return {-FLT_MAX, -FLT_MAX, FLT_MAX, FLT_MAX};
			}

			matrix matrix::scale(float x, float y)
			{
				return {x, 0, 0, y, 0, 0};
			}

			matrix matrix::translation(float x, float y)
			{
				return {1, 0, 0, 1, x, y};
			}

			matrix matrix::operator*(const matrix& m) const
			{
				matrix r;
				r.m11 = m11 * m.m11 + m12 * m.m21;
				r.m12 = m11 * m.m12 + m12 * m.m22;
				r.m21 = m21 * m.m11 + m22 * m.m21;
				r.m22 = m21 * m.m12 + m22 * m.m22;
				r.dx = dx * m.m11 + dy * m.m21 + m.dx;
				r.dy = dx * m.m12 + dy * m.m22 + m.dy;
				return r;
			}

			point matrix::apply(point p) const
			{
				return {p.x * m11 + p.y * m21 + dx, p.x * m12 + p.y * m22 + dy};
			}

			rect matrix::bounds(const rect& r) const
			{
				const point corners[4] = {{r.left, r.top}, {r.right, r.top}, {r.left, r.bottom}, {r.right, r.bottom}};
				rect out = {FLT_MAX, FLT_MAX, -FLT_MAX, -FLT_MAX};

				for(const point& c : corners)
				{
					const point p = apply(c);
					out.left = std::min(out.left, p.x);
					out.top = std::min(out.top, p.y);
					out.right = std::max(out.right, p.x);
					out.bottom = std::max(out.bottom, p.y);
				}

				return out;
			}
		} // namespace draw
	} // namespace display
} // namespace yurba
