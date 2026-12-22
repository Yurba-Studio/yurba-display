#include "filters.h"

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
					// lines blurred at once
					constexpr int k_lanes = 8;
					// up to this deviation the gaussian itself, above it boxes one after another
					constexpr float k_exact_sigma = 2.5f;
					constexpr int k_boxes = 4;

					// How a line is blurred. A box is radius whole pixels a side and a part, edge, of the next ones, so that
					// k_boxes of them have exactly the gaussian's deviation.
					struct blur_plan
					{
							int radius = 0;
							int reach = 0;
							float edge = 0;
							float scale = 1;
							// the gaussian from its middle on; empty for boxes
							std::vector<float> kernel;

							explicit blur_plan(float sigma);
					};

					blur_plan::blur_plan(float sigma)
					{
						if(sigma <= k_exact_sigma)
						{
							radius = static_cast<int>(std::ceil(3 * sigma));
							reach = radius;

							float total = 0;
							for(int k = 0; k <= radius; ++k)
							{
								kernel.push_back(std::exp(-0.5f * k * k / (sigma * sigma)));
								total += k ? 2 * kernel[k] : kernel[k];
							}

							for(float& k : kernel)
								k /= total;

							return;
						}

						// the variance of a gaussian cut off at three sigma, as the exact one above is
						const double variance = 0.9733 * sigma * sigma / k_boxes;
						radius = static_cast<int>((std::sqrt(12 * variance + 1) - 1) / 2);
						reach = k_boxes * (radius + 1);

						const double r = radius;
						const double squares = r * (r + 1) * (2 * r + 1) / 3;
						edge = static_cast<float>((variance * (2 * r + 1) - squares) / (2 * ((r + 1) * (r + 1) - variance)));
						scale = 1 / (2 * radius + 1 + 2 * edge);
					}

					// k_lanes lines of n pixels, interleaved
					class line_blur
					{
						public:
							// goes_on: the first and last pixels repeat past the ends
							line_blur(const blur_plan& plan, int n, bool goes_on)
								: m_plan(plan),
								  m_count(n),
								  m_pad(goes_on ? plan.reach : 0),
								  m_guard(plan.radius + 1),
								  m_lines(size_t(n + 2 * (m_pad + m_guard)) * k_lanes, _mm_setzero_ps()),
								  m_next(m_lines)
							{
							}

							// pixel i of each line
							__m128* pixels(int i) { return m_lines.data() + size_t(i + m_pad + m_guard) * k_lanes; }

							void clear() { std::fill(pixels(0), pixels(m_count), _mm_setzero_ps()); }

							void run();

						private:
							void convolve();
							void box();

							const blur_plan& m_plan;
							const int m_count;
							const int m_pad;
							// clear pixels at both ends, never written
							const int m_guard;
							std::vector<__m128> m_lines;
							std::vector<__m128> m_next;
					};

					void line_blur::run()
					{
						for(int i = 0; i < m_pad; ++i)
						{
							std::copy_n(pixels(0), k_lanes, pixels(i - m_pad));
							std::copy_n(pixels(m_count - 1), k_lanes, pixels(m_count + i));
						}

						if(!m_plan.kernel.empty())
						{
							convolve();
							return;
						}

						for(int pass = 0; pass < k_boxes; ++pass)
							box();
					}

					void line_blur::convolve()
					{
						__m128* out = m_next.data() + (pixels(0) - m_lines.data());
						for(int i = 0; i < m_count; ++i, out += k_lanes)
						{
							const __m128* in = pixels(i);
							const __m128 middle = _mm_set1_ps(m_plan.kernel[0]);

							for(int l = 0; l < k_lanes; ++l)
								out[l] = _mm_mul_ps(in[l], middle);

							for(int k = 1; k <= m_plan.radius; ++k)
							{
								const __m128 weight = _mm_set1_ps(m_plan.kernel[k]);
								const __m128* before = in - ptrdiff_t(k) * k_lanes;
								const __m128* after = in + ptrdiff_t(k) * k_lanes;

								for(int l = 0; l < k_lanes; ++l)
									out[l] = _mm_add_ps(out[l], _mm_mul_ps(_mm_add_ps(before[l], after[l]), weight));
							}
						}

						m_lines.swap(m_next);
					}

					void line_blur::box()
					{
						const int r = m_plan.radius;
						const __m128 edge = _mm_set1_ps(m_plan.edge);
						const __m128 scale = _mm_set1_ps(m_plan.scale);

						const int count = m_count + 2 * m_pad;
						const __m128* in = pixels(-m_pad);
						__m128* out = m_next.data() + (in - m_lines.data());

						__m128 sums[k_lanes];
						std::fill(sums, sums + k_lanes, _mm_setzero_ps());
						for(int k = 0; k <= std::min(r, count - 1); ++k)
							for(int l = 0; l < k_lanes; ++l)
								sums[l] = _mm_add_ps(sums[l], in[k * k_lanes + l]);

						for(int i = 0; i < count; ++i, in += k_lanes, out += k_lanes)
						{
							const __m128* leaving = in - ptrdiff_t(r) * k_lanes;
							const __m128* entering = in + ptrdiff_t(r + 1) * k_lanes;

							for(int l = 0; l < k_lanes; ++l)
							{
								const __m128 ends = _mm_mul_ps(_mm_add_ps(leaving[l - k_lanes], entering[l]), edge);
								out[l] = _mm_mul_ps(_mm_add_ps(sums[l], ends), scale);
								sums[l] = _mm_add_ps(sums[l], _mm_sub_ps(entering[l], leaving[l]));
							}
						}

						m_lines.swap(m_next);
					}

					// 1.0 of the 16 bits a channel has between the two directions
					constexpr float k_whole = 32640;

					uint64_t store_wide(__m128 c)
					{
						const __m128i v = _mm_cvtps_epi32(_mm_mul_ps(c, _mm_set1_ps(k_whole)));

						uint64_t out;
						_mm_storel_epi64(reinterpret_cast<__m128i*>(&out), _mm_packs_epi32(v, v));
						return out;
					}

					__m128 load_wide(uint64_t p)
					{
						// rounding may have left a little below 0
						const __m128i zero = _mm_setzero_si128();
						const __m128i v = _mm_max_epi16(_mm_loadl_epi64(reinterpret_cast<const __m128i*>(&p)), zero);
						return _mm_mul_ps(_mm_cvtepi32_ps(_mm_unpacklo_epi16(v, zero)), _mm_set1_ps(1 / k_whole));
					}

					// the image's rows with mx clear pixels on both sides, blurred when plan says so
					std::vector<uint64_t> blurred_rows(const pixmap& in, const blur_plan& plan, int mx, bool goes_on, bool blur)
					{
						const int in_w = static_cast<int>(in.width());
						const int h = static_cast<int>(in.height());
						const int w = in_w + 2 * mx;

						std::vector<uint64_t> out(size_t(w) * h);
						line_blur lines(plan, w, goes_on);

						for(int y = 0; y < h; y += k_lanes)
						{
							const int lanes = std::min(k_lanes, h - y);
							lines.clear();

							for(int l = 0; l < lanes; ++l)
							{
								const uint32_t* from = in.row(y + l);
								__m128* to = lines.pixels(mx) + l;

								for(int x = 0; x < in_w; ++x)
									to[size_t(x) * k_lanes] = load(from[x]);
							}

							if(blur) lines.run();

							for(int l = 0; l < lanes; ++l)
							{
								const __m128* from = lines.pixels(0) + l;
								uint64_t* to = &out[size_t(y + l) * w];

								for(int x = 0; x < w; ++x)
									to[x] = store_wide(from[size_t(x) * k_lanes]);
							}
						}

						return out;
					}

					// in is w pixels wide; out has my more rows above and below it
					void blur_columns(const std::vector<uint64_t>& in, pixmap& out, const blur_plan& plan, int my, bool goes_on, bool blur)
					{
						const int w = static_cast<int>(out.width());
						const int h = static_cast<int>(out.height());
						line_blur lines(plan, h, goes_on);

						for(int x = 0; x < w; x += k_lanes)
						{
							const int lanes = std::min(k_lanes, w - x);
							lines.clear();

							for(int y = my; y < h - my; ++y)
							{
								const uint64_t* from = &in[size_t(y - my) * w + x];
								__m128* to = lines.pixels(y);

								for(int l = 0; l < lanes; ++l)
									to[l] = load_wide(from[l]);
							}

							if(blur) lines.run();

							for(int y = 0; y < h; ++y)
							{
								const __m128* from = lines.pixels(y);
								uint32_t* to = out.row(y) + x;

								for(int l = 0; l < lanes; ++l)
									to[l] = store(from[l]);
							}
						}
					}
				} // namespace

				raster_image blurred(const raster_image& source, float sigma, bool soft, bool across, bool down)
				{
					if(!source.px || !source.px->width() || !source.px->height() || !(sigma > 0)) return source;

					const raster_image in = plain(source);
					const blur_plan plan(sigma);
					const int mx = soft && across ? plan.reach : 0;
					const int my = soft && down ? plan.reach : 0;

					const std::vector<uint64_t> rows = blurred_rows(*in.px, plan, mx, !soft, across);
					raster_image out = {std::make_shared<pixmap>(in.px->width() + 2 * mx, in.px->height() + 2 * my, alpha::premultiplied),
					                    in.x - mx, in.y - my};

					blur_columns(rows, *out.px, plan, my, !soft, down);
					return out;
				}
			} // namespace cpu
		} // namespace draw
	} // namespace display
} // namespace yurba
