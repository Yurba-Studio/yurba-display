#pragma once

#include <yurba/display/draw.h>

namespace yurba
{
	namespace display
	{
		namespace draw
		{
			namespace d2d
			{
				// Draws the shadow from a bitmap of it, shared by the device's contexts and kept while it is used. visible: the
				// target's part that shows, in its pixels. idle: a context of the device that isn't drawing, to make the bitmap
				// with. False: not one to keep (turned, mirrored, too large).
				bool draw_kept_shadow(context& c, const box_shadow& s, const rect& visible, const std::function<context*()>& idle);

				// any thread
				void trim_shadows(uint32_t unused_ms);
			} // namespace d2d
		} // namespace draw
	} // namespace display
} // namespace yurba
