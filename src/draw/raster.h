#pragma once

#include <yurba/display/draw.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace yurba
{
	namespace display
	{
		namespace draw
		{
			// Coverage of filled outlines in sparse strips: rows of four pixels, partly covered stretches as alpha and fully
			// covered ones as spans.
			namespace raster
			{
				struct line
				{
						float x0 = 0;
						float y0 = 0;
						float x1 = 0;
						float y1 = 0;
				};

				// The outline of p in the space m takes it to, every figure closed. False for shapes only a backend can take
				// apart (combined, native).
				bool flatten(const path& p, const matrix& m, std::vector<line>& out, fill_rule& rule);

				// The outline of p stroked, and the rule it fills by.
				bool widen(const path& p, const matrix& m, float width, const stroke* style, std::vector<line>& out, fill_rule& rule);

				constexpr int k_rows = 4;

				// four rows of w alpha values, one row after another, at alpha in the coverage
				struct strip
				{
						int x = 0;
						int y = 0;
						int w = 0;
						uint32_t alpha = 0;
				};

				struct span
				{
						int left = 0;
						int top = 0;
						int right = 0;
						int bottom = 0;
				};

				struct coverage
				{
						std::vector<strip> strips;
						std::vector<span> spans;
						std::vector<uint8_t> alpha;

						void clear();
				};

				struct area
				{
						int left = 0;
						int top = 0;
						int right = 0;
						int bottom = 0;
				};

				inline bool is_empty(const area& a)
				{
					return a.right <= a.left || a.bottom <= a.top;
				}

				inline rect to_rect(const area& a)
				{
					if(is_empty(a)) return {};

					return {static_cast<float>(a.left), static_cast<float>(a.top), static_cast<float>(a.right),
					        static_cast<float>(a.bottom)};
				}

				inline area intersect(const area& a, const area& b)
				{
					return {std::max(a.left, b.left), std::max(a.top, b.top), std::min(a.right, b.right), std::min(a.bottom, b.bottom)};
				}

				inline area united(const area& a, const area& b)
				{
					if(is_empty(a)) return b;
					if(is_empty(b)) return a;

					return {std::min(a.left, b.left), std::min(a.top, b.top), std::max(a.right, b.right), std::max(a.bottom, b.bottom)};
				}

				// the whole pixels r touches
				inline area outward(const rect& r)
				{
					const auto whole = [](float v)
					{
						return static_cast<int>(std::clamp(v, -1e9f, 1e9f));
					};

					return {whole(std::floor(r.left)), whole(std::floor(r.top)), whole(std::ceil(r.right)), whole(std::ceil(r.bottom))};
				}

				// The coverage of lines filled with rule, inside clip.
				void fill(const std::vector<line>& lines, fill_rule rule, const area& clip, coverage& out);
			} // namespace raster
		} // namespace draw
	} // namespace display
} // namespace yurba
