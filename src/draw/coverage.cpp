#include "raster.h"

#include <emmintrin.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>

namespace yurba
{
	namespace display
	{
		namespace draw
		{
			namespace raster
			{
				namespace
				{
					// The fill rule is applied to each sub-row's summed area: edges of different winding meeting in one
					// pixel are then wrong only within a quarter of it.
					constexpr int k_subrows = 4;
					constexpr int k_band = k_rows * k_subrows;

					// How much each sub-row's coverage changes at a pixel: rows[s] has the s-th sub-row of the band's pixel rows.
					struct column
					{
							__m128 rows[k_subrows];
					};

					int floor_div(int v, int d)
					{
						return v >= 0 ? v / d : -((-v + d - 1) / d);
					}

					// kept by each thread, so filling a small shape allocates nothing
					struct scratch
					{
							// of one band, zero between the bands
							std::vector<column> columns;
							// a bit for each four columns with a change
							std::vector<uint64_t> touched;
							// the lines of band b are items[starts[b]] to items[starts[b + 1]]
							std::vector<uint32_t> starts;
							std::vector<uint32_t> items;
							std::vector<uint8_t> strip;
							std::vector<span> spans;
							std::vector<size_t> above;
							std::vector<size_t> now;
					};

					// The changes of one band's columns.
					class band_cells
					{
						public:
							// left is the first column, a whole tile
							band_cells(scratch& s, int left, const area& clip) : m_s(s), m_left(left), m_clip(clip) {}

							void start(int y) { m_y = y; }

							// the part of l within the band
							void add(const line& l)
							{
								const bool down = l.y0 <= l.y1;
								const float y0 = (down ? l.y0 : l.y1) * k_subrows;
								const float y1 = (down ? l.y1 : l.y0) * k_subrows;
								const float x0 = down ? l.x0 : l.x1;
								const float x1 = down ? l.x1 : l.x0;
								const float dir = down ? 1.0f : -1.0f;
								const float dxdy = (x1 - x0) / (y1 - y0);

								// too low to cover anything
								if(!std::isfinite(dxdy)) return;

								const int first = m_y * k_subrows;
								const float from = std::max(y0, static_cast<float>(std::max(m_y, m_clip.top) * k_subrows));
								const float to = std::min(y1, static_cast<float>(std::min(m_y + k_rows, m_clip.bottom) * k_subrows));
								const float left = static_cast<float>(m_clip.left);
								const float right = static_cast<float>(m_clip.right);
								const bool inside = std::min(x0, x1) >= left && std::max(x0, x1) <= right;

								float y = from;
								float x = x0 + (from - y0) * dxdy;
								for(int row = static_cast<int>(std::floor(from)); y < to; ++row)
								{
									const float next = std::min(to, static_cast<float>(row + 1));
									const float next_x = x0 + (next - y0) * dxdy;

									if(inside)
										piece(row - first, std::clamp(x, left, right), std::clamp(next_x, left, right), dir * (next - y));
									else
										cut_piece(row - first, {x, y, next_x, next}, dxdy, dir);

									y = next;
									x = next_x;
								}
							}

						private:
							// right of the clip a line covers nothing in it, left of it all of it: cut where the line crosses the sides
							void cut_piece(int row, const line& l, float dxdy, float dir)
							{
								const float left = static_cast<float>(m_clip.left);
								const float right = static_cast<float>(m_clip.right);
								float ys[4] = {l.y0, l.y1, l.y1, l.y1};
								int n = 2;

								for(float side : {left, right})
								{
									const float y = dxdy != 0 ? l.y0 + (side - l.x0) / dxdy : l.y0;
									if(y > l.y0 && y < l.y1) ys[n++] = y;
								}

								std::sort(ys, ys + n);

								const auto x_at = [&](float y)
								{
									return std::clamp(l.x0 + (y - l.y0) * dxdy, left, right);
								};

								for(int s = 0; s + 1 < n; ++s)
									if(ys[s + 1] > ys[s]) piece(row, x_at(ys[s]), x_at(ys[s + 1]), dir * (ys[s + 1] - ys[s]));
							}

							// A line from xa to xb over the part d of a sub-row. Sums along the sub-row give each pixel the part of it
							// right of the line times d; every pixel past the line gets all of d.
							void piece(int row, float xa, float xb, float d)
							{
								const float lo = std::min(xa, xb);
								const float hi = std::max(xa, xb);
								const int first = static_cast<int>(std::floor(lo));
								const int last = static_cast<int>(std::floor(hi));

								if(first >= m_clip.right) return;

								if(first == last)
								{
									const float covered = d * (first + 1 - (lo + hi) * 0.5f);
									change(first, row, covered);
									change(first + 1, row, d - covered);
									return;
								}

								// the integral of the part of a pixel right of x = v, the pixel's left edge at 0
								const auto k = [](float v)
								{
									return v <= 0 ? v : v >= 1 ? 0.5f : v - v * v / 2;
								};

								const float per_pixel = d / (hi - lo);
								float prev = 0;
								for(int x = first; x <= last; ++x)
								{
									const float covered = per_pixel * (k(hi - x) - k(lo - x));
									change(x, row, covered - prev);
									prev = covered;
								}

								change(last + 1, row, d - prev);
							}

							void change(int x, int row, float delta)
							{
								if(x >= m_clip.right) return;

								const int at = x - m_left;
								const int tile = at / k_rows;
								m_s.touched[tile / 64] |= uint64_t{1} << (tile % 64);
								reinterpret_cast<float*>(&m_s.columns[at].rows[row % k_subrows])[row / k_subrows] += delta;
							}

							scratch& m_s;
							const int m_left;
							const area m_clip;
							int m_y = 0;
					};

					// One band's strips and spans, left to right, neighbours of a kind joined.
					class band_writer
					{
						public:
							band_writer(scratch& s, coverage& out, const area& clip, int left)
								: m_out(out),
								  m_spans(s.spans),
								  m_rows(s.strip.data()),
								  m_stride(static_cast<int>(s.strip.size()) / k_rows),
								  m_left(left),
								  m_top(clip.top),
								  m_bottom(clip.bottom)
							{
							}

							void start(int y)
							{
								m_y = y;
								m_spans.clear();

								// rows outside the clip don't keep a stretch from being fully covered
								alignas(16) uint8_t outside[16];
								for(int r = 0; r < k_rows; ++r)
									std::memset(outside + r * k_rows, y + r >= m_top && y + r < m_bottom ? 0 : 255, k_rows);

								m_outside = _mm_load_si128(reinterpret_cast<const __m128i*>(outside));
							}

							// a row after another of the same alpha in each; alphas has four of each row
							void flat(int x0, int x1, __m128i alphas)
							{
								if(x1 <= x0 || whole(x0, x1, alphas)) return;

								alignas(16) uint8_t a[16];
								_mm_store_si128(reinterpret_cast<__m128i*>(a), alphas);

								for(int r = 0; r < k_rows; ++r)
									std::memset(row(r) + x0, a[r * k_rows], x1 - x0);
							}

							// four columns of four rows
							void tile(int x0, __m128i alphas)
							{
								if(whole(x0, x0 + k_rows, alphas)) return;

								alignas(16) uint8_t a[16];
								_mm_store_si128(reinterpret_cast<__m128i*>(a), alphas);

								for(int r = 0; r < k_rows; ++r)
									std::memcpy(row(r) + x0, a + r * k_rows, k_rows);
							}

							void close()
							{
								if(m_kind == kind::strip)
								{
									const int w = m_end - m_start;
									const size_t at = m_out.alpha.size();
									m_out.strips.push_back({m_start, m_y, w, static_cast<uint32_t>(at)});
									m_out.alpha.resize(at + size_t(w) * k_rows);

									for(int r = 0; r < k_rows; ++r)
										std::memcpy(&m_out.alpha[at + size_t(r) * w], row(r) + m_start, w);
								}

								if(m_kind == kind::span)
									m_spans.push_back({m_start, std::max(m_y, m_top), m_end, std::min(m_y + k_rows, m_bottom)});

								m_kind = kind::none;
							}

						private:
							enum class kind
							{
								none,
								strip,
								span
							};

							uint8_t* row(int r) const { return m_rows + size_t(r) * m_stride - m_left; }

							// true when there is nothing to keep of the alphas: nothing covered, or all
							bool whole(int x0, int x1, __m128i alphas)
							{
								if(_mm_movemask_epi8(_mm_cmpeq_epi8(alphas, _mm_setzero_si128())) == 0xffff)
								{
									close();
									return true;
								}

								const __m128i filled = _mm_or_si128(alphas, m_outside);
								const bool full = _mm_movemask_epi8(_mm_cmpeq_epi8(filled, _mm_set1_epi8(-1))) == 0xffff;
								const kind wanted = full ? kind::span : kind::strip;

								if(m_kind != wanted || m_end != x0)
								{
									close();
									m_kind = wanted;
									m_start = x0;
								}

								m_end = x1;
								return full;
							}

							coverage& m_out;
							std::vector<span>& m_spans;
							uint8_t* m_rows;
							const int m_stride;
							const int m_left;
							const int m_top;
							const int m_bottom;
							int m_y = 0;
							__m128i m_outside{};
							kind m_kind = kind::none;
							int m_start = 0;
							int m_end = 0;
					};

					// the four pixel rows' alphas, as 32-bit numbers
					__m128i alphas_of(const __m128 (&sums)[k_subrows], fill_rule rule)
					{
						const __m128 no_sign = _mm_castsi128_ps(_mm_set1_epi32(0x7fffffff));
						__m128 total = _mm_setzero_ps();

						for(const __m128& sum : sums)
						{
							__m128 s = _mm_and_ps(sum, no_sign);
							if(rule == fill_rule::even_odd)
							{
								const __m128 pairs = _mm_cvtepi32_ps(_mm_cvttps_epi32(_mm_mul_ps(s, _mm_set1_ps(0.5f))));
								s = _mm_sub_ps(s, _mm_add_ps(pairs, pairs));
								s = _mm_min_ps(s, _mm_sub_ps(_mm_set1_ps(2), s));
							}

							total = _mm_add_ps(total, _mm_min_ps(s, _mm_set1_ps(1)));
						}

						return _mm_cvtps_epi32(_mm_mul_ps(total, _mm_set1_ps(255.0f / k_subrows)));
					}

					// columns of 32-bit alphas to rows of bytes
					__m128i transposed(const __m128i (&c)[k_rows])
					{
						const __m128i columns = _mm_packus_epi16(_mm_packs_epi32(c[0], c[1]), _mm_packs_epi32(c[2], c[3]));
						const __m128i pairs = _mm_unpacklo_epi8(columns, _mm_srli_si128(columns, 8));
						return _mm_unpacklo_epi8(pairs, _mm_srli_si128(pairs, 8));
					}

					// the band's changes summed up and cleared
					void write_band(scratch& s, fill_rule rule, const area& clip, int left, band_writer& out)
					{
						__m128 sums[k_subrows] = {};
						int from = clip.left;

						const auto run = [&](int to)
						{
							const __m128i a = alphas_of(sums, rule);
							const __m128i same[k_rows] = {a, a, a, a};
							out.flat(from, std::min(to, clip.right), transposed(same));
						};

						for(size_t word = 0; word < s.touched.size(); ++word)
						{
							for(uint64_t bits = s.touched[word]; bits; bits &= bits - 1)
							{
								const int tile = static_cast<int>(word) * 64 + std::countr_zero(bits);
								const int x = left + tile * k_rows;

								// no changes between the last tile and this one: each row keeps its coverage
								if(x > from) run(x);

								column* columns = &s.columns[size_t(tile) * k_rows];
								__m128i alphas[k_rows];

								for(int c = 0; c < k_rows; ++c)
								{
									for(int k = 0; k < k_subrows; ++k)
										sums[k] = _mm_add_ps(sums[k], columns[c].rows[k]);

									alphas[c] = x + c < clip.right ? alphas_of(sums, rule) : _mm_setzero_si128();
								}

								std::fill_n(columns, k_rows, column{});
								out.tile(x, transposed(alphas));
								from = x + k_rows;
							}

							s.touched[word] = 0;
						}

						run(clip.right);
						out.close();
					}

					// the bands each line crosses; false if none does
					bool sort_lines(const std::vector<line>& lines, const area& clip, int first_band, int bands, scratch& s)
					{
						const float top = static_cast<float>(clip.top);
						const float bottom = static_cast<float>(clip.bottom);
						const float right = static_cast<float>(clip.right);

						const auto range = [&](const line& l, int& from, int& to)
						{
							const float low = std::max(std::min(l.y0, l.y1), top);
							const float high = std::min(std::max(l.y0, l.y1), bottom);
							if(!(high > low) || std::min(l.x0, l.x1) >= right) return false;

							from = floor_div(static_cast<int>(std::floor(low)), k_rows) - first_band;
							to = floor_div(static_cast<int>(std::ceil(high)) - 1, k_rows) - first_band;
							return true;
						};

						s.starts.assign(size_t(bands) + 1, 0);

						int from = 0;
						int to = 0;
						for(const line& l : lines)
							if(range(l, from, to))
								for(int b = from; b <= to; ++b)
									++s.starts[b];

						uint32_t total = 0;
						for(uint32_t& start : s.starts)
							start = total += start;

						// filled from the ends, which leaves each band's start
						s.items.resize(total);
						for(size_t i = lines.size(); i-- > 0;)
							if(range(lines[i], from, to))
								for(int b = from; b <= to; ++b)
									s.items[--s.starts[b]] = static_cast<uint32_t>(i);

						return total > 0;
					}

					// spans that go on under one that ended on the band's top make it longer
					void join_spans(scratch& s, coverage& out)
					{
						s.now.clear();
						for(const span& sp : s.spans)
						{
							const auto same = [&](size_t k)
							{
								const span& o = out.spans[k];
								return o.left == sp.left && o.right == sp.right && o.bottom == sp.top;
							};

							const auto it = std::find_if(s.above.begin(), s.above.end(), same);
							if(it != s.above.end())
							{
								out.spans[*it].bottom = sp.bottom;
								s.now.push_back(*it);
								continue;
							}

							s.now.push_back(out.spans.size());
							out.spans.push_back(sp);
						}

						std::swap(s.above, s.now);
					}
				} // namespace

				void coverage::clear()
				{
					strips.clear();
					spans.clear();
					alpha.clear();
				}

				void fill(const std::vector<line>& lines, fill_rule rule, const area& clip, coverage& out)
				{
					if(is_empty(clip) || lines.empty()) return;

					// what of the clip the lines reach
					rect box = {lines[0].x0, lines[0].y0, lines[0].x0, lines[0].y0};
					for(const line& l : lines)
					{
						box.left = std::min({box.left, l.x0, l.x1});
						box.right = std::max({box.right, l.x0, l.x1});
						box.top = std::min({box.top, l.y0, l.y1});
						box.bottom = std::max({box.bottom, l.y0, l.y1});
					}

					const area reach = intersect(outward(box), clip);
					if(is_empty(reach)) return;

					static thread_local scratch s;

					const int first_band = floor_div(reach.top, k_rows);
					const int bands = floor_div(reach.bottom - 1, k_rows) - first_band + 1;
					if(!sort_lines(lines, reach, first_band, bands, s)) return;

					const int left = floor_div(reach.left, k_rows) * k_rows;
					const int tiles = (reach.right - left + k_rows - 1) / k_rows;
					s.columns.resize(std::max(s.columns.size(), size_t(tiles) * k_rows));
					s.touched.assign((size_t(tiles) + 63) / 64, 0);
					s.strip.resize(size_t(tiles) * k_rows * k_rows);
					s.above.clear();

					band_cells cells(s, left, reach);
					band_writer writer(s, out, reach, left);

					for(int b = 0; b < bands; ++b)
					{
						if(s.starts[b] == s.starts[b + 1]) continue;

						const int y = (first_band + b) * k_rows;
						cells.start(y);
						for(uint32_t i = s.starts[b]; i < s.starts[b + 1]; ++i)
							cells.add(lines[s.items[i]]);

						writer.start(y);
						write_band(s, rule, reach, left, writer);
						join_spans(s, out);
					}
				}
			} // namespace raster
		} // namespace draw
	} // namespace display
} // namespace yurba
