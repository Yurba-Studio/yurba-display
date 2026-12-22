#include "cpu.h"

#include <algorithm>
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
					// Abramowitz and Stegun 7.1.26
					float erf(float x)
					{
						const float t = 1 / (1 + 0.3275911f * std::abs(x));
						const float poly =
							((((1.061405429f * t - 1.453152027f) * t + 1.421413741f) * t - 0.284496736f) * t + 0.254829592f) * t;
						const float y = 1 - poly * std::exp(-x * x);
						return x < 0 ? -y : y;
					}

					float corner_inset(float d, float rx, float ry)
					{
						if(d <= 0 || ry <= 0) return 0;

						return rx * (1 - std::sqrt(std::clamp(1 - d * d / (ry * ry), 0.0f, 1.0f)));
					}

					// where row y of the box starts and ends
					std::pair<float, float> row_span(float y, const rounded_box& b)
					{
						const rect& r = b.r;
						if(y <= r.top || y >= r.bottom) return {0.0f, 0.0f};

						const float from_top = r.top - y;
						const float from_bottom = y - r.bottom;
						const float left = std::max(corner_inset(from_top + b.radii[0].height, b.radii[0].width, b.radii[0].height),
						                            corner_inset(from_bottom + b.radii[3].height, b.radii[3].width, b.radii[3].height));
						const float right = std::max(corner_inset(from_top + b.radii[1].height, b.radii[1].width, b.radii[1].height),
						                             corner_inset(from_bottom + b.radii[2].height, b.radii[2].width, b.radii[2].height));

						return {r.left + left, r.right - right};
					}

					// signed distance to the box with its corner nearest p
					float rounded_distance(point p, const rounded_box& b)
					{
						const rect& r = b.r;
						const bool left = p.x < (r.left + r.right) / 2;
						const bool top = p.y < (r.top + r.bottom) / 2;
						const size corner = b.radii[top ? (left ? 0 : 1) : (left ? 3 : 2)];

						const float hw = r.width() / 2;
						const float hh = r.height() / 2;
						const float rx = std::min(corner.width, hw);
						const float ry = std::min(corner.height, hh);

						const float qx = std::abs(p.x - (r.left + r.right) / 2) - (hw - rx);
						const float qy = std::abs(p.y - (r.top + r.bottom) / 2) - (hh - ry);
						if(rx <= 0 || ry <= 0) return std::max(qx, qy);

						if(qx > 0 && qy > 0)
						{
							// the ellipse's implicit function over its gradient: exact on circles, close on ellipses
							const float l = std::hypot(qx / rx, qy / ry);
							return (l - 1) * l / std::max(std::hypot(qx / (rx * rx), qy / (ry * ry)), 1e-6f);
						}

						if(qx > 0) return qx - rx;
						if(qy > 0) return qy - ry;

						return std::max(qx - rx, qy - ry);
					}
				} // namespace

				// the box blurred by a gaussian of sigma at p: exact across, sampled down
				float blurred_box(point p, const rounded_box& b, float sigma)
				{
					const rect& r = b.r;
					if(r.right <= r.left || r.bottom <= r.top) return 0;

					const float k = 0.70710678f / sigma;
					const auto across = [&](float lo, float hi)
					{
						return 0.5f * (erf((hi - p.x) * k) - erf((lo - p.x) * k));
					};

					const float lo = std::max(r.top, p.y - 4 * sigma);
					const float hi = std::min(r.bottom, p.y + 4 * sigma);
					if(hi <= lo) return 0;

					const int n = std::clamp(static_cast<int>((hi - lo) / std::max(sigma * 0.5f, 0.5f)), 8, 64);
					const float step = (hi - lo) / n;

					float sum = 0;
					for(int i = 0; i < n; ++i)
					{
						const float y = lo + (i + 0.5f) * step;
						const float t = y - p.y;

						const auto [x0, x1] = row_span(y, b);
						if(x1 > x0) sum += std::exp(-t * t / (2 * sigma * sigma)) * across(x0, x1);
					}

					return sum * step / (sigma * 2.5066283f);
				}

				// a pixel's coverage of the box; pixel is a device pixel's size in the box's space
				float box_cover(const rounded_box& b, point p, float pixel)
				{
					if(b.r.empty()) return 0;

					return std::clamp(0.5f - rounded_distance(p, b) / pixel, 0.0f, 1.0f);
				}
			} // namespace cpu
		} // namespace draw
	} // namespace display
} // namespace yurba
