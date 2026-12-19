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
					// Catmull-Rom, the cubic Direct2D uses
					float catmull_rom(float x)
					{
						x = std::abs(x);
						if(x < 1) return (1.5f * x - 2.5f) * x * x + 1;
						if(x < 2) return ((-0.5f * x + 2.5f) * x - 4) * x + 2;

						return 0;
					}

					// how an output pixel's centre along an axis maps to the input, and the kernel's stretch
					struct axis
					{
							float scale = 1;
							float offset = 0;
							float stretch = 1;

							axis(float from_lo, float from_hi, float to_lo, float to_hi, bool high_quality)
							{
								scale = (from_hi - from_lo) / (to_hi - to_lo);
								offset = from_lo - to_lo * scale;
								stretch = high_quality ? std::max(1.0f, scale) : 1.0f;
							}
					};

					// the weighted sum along one axis at output centre p; texel(k) reads input texel k, clamped to [lo, hi)
					template<class Texel>
					rgba filtered(const axis& a, float p, int lo, int hi, const Texel& texel)
					{
						const float at = p * a.scale + a.offset;
						const int first = static_cast<int>(std::ceil(at - 0.5f - 2 * a.stretch));
						const int last = static_cast<int>(std::floor(at - 0.5f + 2 * a.stretch));

						rgba sum;
						float weights = 0;
						for(int k = first; k <= last; ++k)
						{
							const float w = catmull_rom((k + 0.5f - at) / a.stretch);
							const rgba c = texel(std::clamp(k, lo, hi - 1));
							sum.r += w * c.r;
							sum.g += w * c.g;
							sum.b += w * c.b;
							sum.a += w * c.a;
							weights += w;
						}

						if(weights == 0) return {};

						return {sum.r / weights, sum.g / weights, sum.b / weights, sum.a / weights};
					}
				} // namespace

				raster_image resampled(const pixmap& px, const rect& s, const rect& d, bool high_quality, const raster::area& area)
				{
					const raster::area in =
						intersect({0, 0, static_cast<int>(px.width()), static_cast<int>(px.height())}, raster::outward(s));
					if(is_empty(in) || is_empty(area)) return {};

					const axis x(s.left, s.right, d.left, d.right, high_quality);
					const axis y(s.top, s.bottom, d.top, d.bottom, high_quality);

					// the rows the second pass reads
					const float reach = 2 * y.stretch + 1;
					const int top = std::max(in.top, static_cast<int>(std::floor((area.top + 0.5f) * y.scale + y.offset - reach)));
					const int bottom = std::min(in.bottom, static_cast<int>(std::ceil((area.bottom - 0.5f) * y.scale + y.offset + reach)));
					if(bottom <= top) return {};

					const int w = area.right - area.left;
					const int h = area.bottom - area.top;
					std::vector<rgba> across(size_t(w) * (bottom - top));
					for(int row = top; row < bottom; ++row)
					{
						const auto texel = [&](int k)
						{
							return px.texel(k, row);
						};
						for(int c = 0; c < w; ++c)
							across[size_t(row - top) * w + c] = filtered(x, area.left + c + 0.5f, in.left, in.right, texel);
					}

					raster_image out;
					out.px = std::make_shared<pixmap>(w, h, alpha::premultiplied);
					out.x = area.left;
					out.y = area.top;
					for(int r = 0; r < h; ++r)
					{
						uint32_t* dst = out.px->row(r);
						for(int c = 0; c < w; ++c)
						{
							const auto texel = [&](int k)
							{
								return across[size_t(k - top) * w + c];
							};
							rgba v = filtered(y, area.top + r + 0.5f, in.top, in.bottom, texel);

							// Catmull-Rom overshoots; keep the colour premultiplied
							v.a = std::clamp(v.a, 0.0f, 1.0f);
							v.r = std::clamp(v.r, 0.0f, v.a);
							v.g = std::clamp(v.g, 0.0f, v.a);
							v.b = std::clamp(v.b, 0.0f, v.a);
							dst[c] = pack(v);
						}
					}

					return out;
				}
			} // namespace cpu
		} // namespace draw
	} // namespace display
} // namespace yurba
