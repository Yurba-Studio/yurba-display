#include "cpu.h"
#include "../bounds.h"

#include <dwrite_3.h>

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
				std::shared_ptr<image> record(const std::function<void(context&)>& draw)
				{
					std::unique_ptr<context> maker = new_context({});

					const auto extent = [](image& i)
					{
						const raster_image r = evaluate(i);
						if(!r.px) return rect{};

						return rect{static_cast<float>(r.x), static_cast<float>(r.y), static_cast<float>(r.x + r.px->width()),
						            static_cast<float>(r.y + r.px->height())};
					};

					bounds_context b(*maker, extent);
					draw(b);

					const rect r = b.reached();
					if(r.empty()) return recorded({});

					const int x = static_cast<int>(std::floor(r.left));
					const int y = static_cast<int>(std::floor(r.top));
					const int w = static_cast<int>(std::ceil(r.right)) - x;
					const int h = static_cast<int>(std::ceil(r.bottom)) - y;
					if(w <= 0 || h <= 0 || w > 16384 || h > 16384) return recorded({});

					auto px = std::make_shared<pixmap>(w, h, alpha::premultiplied);
					std::unique_ptr<context> c = new_context({static_cast<float>(x), static_cast<float>(y)});

					c->set_target(px.get());
					c->begin_draw();
					draw(*c);
					c->end_draw();
					c->set_target(nullptr);

					return recorded({px, x, y});
				}
			} // namespace cpu
		} // namespace draw
	} // namespace display
} // namespace yurba
