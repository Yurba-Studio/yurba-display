#include "cpu.h"

#include <algorithm>
#include <cstring>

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
					// Colours of two pixels here are 16-bit numbers, 255 * 256 for one, in the order of the pixel's bytes.

					// s over the pixels in the low half of d
					__m128i over(__m128i s, __m128i d)
					{
						const __m128i zero = _mm_setzero_si128();
						const __m128i wide = _mm_unpacklo_epi8(d, d);
						const __m128i a = _mm_shufflehi_epi16(_mm_shufflelo_epi16(s, 0xff), 0xff);
						const __m128i kept = _mm_sub_epi16(_mm_unpacklo_epi8(zero, d), _mm_mulhi_epu16(wide, a));
						return _mm_srli_epi16(_mm_adds_epu16(_mm_adds_epu16(s, kept), _mm_set1_epi16(128)), 8);
					}

					// times two coverages in bytes, each in all four places of its pixel
					__m128i covered(__m128i s, __m128i cover)
					{
						return _mm_mulhi_epu16(s, _mm_unpacklo_epi8(cover, cover));
					}

					// each byte of four four times
					__m128i spread(const uint8_t* cover)
					{
						int bytes;
						std::memcpy(&bytes, cover, 4);

						const __m128i v = _mm_cvtsi32_si128(bytes);
						const __m128i twice = _mm_unpacklo_epi8(v, v);
						return _mm_unpacklo_epi16(twice, twice);
					}

					__m128i high_half(__m128i v)
					{
						return _mm_unpackhi_epi64(v, v);
					}

					// two colours as 16-bit numbers
					__m128i numbers(__m128 a, __m128 b)
					{
						// there are only signed 32 to 16 bit conversions
						const __m128 scale = _mm_set1_ps(255 * 256);
						const __m128i half = _mm_set1_epi32(32768);
						const __m128i x = _mm_sub_epi32(_mm_cvtps_epi32(_mm_mul_ps(a, scale)), half);
						const __m128i y = _mm_sub_epi32(_mm_cvtps_epi32(_mm_mul_ps(b, scale)), half);
						const __m128i v = _mm_xor_si128(_mm_packs_epi32(x, y), _mm_set1_epi16(-32768));

						constexpr int bgra = _MM_SHUFFLE(3, 0, 1, 2);
						return _mm_shufflehi_epi16(_mm_shufflelo_epi16(v, bgra), bgra);
					}

					__m128i four_over(__m128i low, __m128i high, __m128i d)
					{
						return _mm_packus_epi16(over(low, d), over(high, high_half(d)));
					}
				} // namespace

				void blend_solid(uint32_t* dst, int n, const rgba& color, const uint8_t* cover)
				{
					if(!cover && color.a >= 1)
					{
						std::fill_n(dst, n, pack(color));
						return;
					}

					const __m128 c = _mm_loadu_ps(&color.r);
					const __m128i s = numbers(c, c);

					const auto four = [&](uint32_t* at, const uint8_t* bytes)
					{
						__m128i low = s;
						__m128i high = s;

						if(bytes)
						{
							const __m128i covers = spread(bytes);
							low = covered(s, covers);
							high = covered(s, high_half(covers));
						}

						auto* pixels = reinterpret_cast<__m128i*>(at);
						_mm_storeu_si128(pixels, four_over(low, high, _mm_loadu_si128(pixels)));
					};

					int i = 0;
					for(; i + 4 <= n; i += 4)
						four(dst + i, cover ? cover + i : nullptr);

					if(i == n) return;

					uint32_t last[4] = {};
					uint8_t last_cover[4] = {};
					std::copy(dst + i, dst + n, last);
					if(cover) std::copy(cover + i, cover + n, last_cover);

					four(last, cover ? last_cover : nullptr);
					std::copy_n(last, n - i, dst + i);
				}

				void blend_over(uint32_t* dst, int n, const rgba* src, const uint8_t* cover)
				{
					const auto four = [](uint32_t* at, const rgba* s, const uint8_t* bytes)
					{
						__m128i low = numbers(_mm_loadu_ps(&s[0].r), _mm_loadu_ps(&s[1].r));
						__m128i high = numbers(_mm_loadu_ps(&s[2].r), _mm_loadu_ps(&s[3].r));

						if(bytes)
						{
							const __m128i covers = spread(bytes);
							low = covered(low, covers);
							high = covered(high, high_half(covers));
						}

						auto* pixels = reinterpret_cast<__m128i*>(at);
						_mm_storeu_si128(pixels, four_over(low, high, _mm_loadu_si128(pixels)));
					};

					int i = 0;
					for(; i + 4 <= n; i += 4)
						four(dst + i, src + i, cover ? cover + i : nullptr);

					if(i == n) return;

					uint32_t last[4] = {};
					rgba last_src[4] = {};
					uint8_t last_cover[4] = {};
					std::copy(dst + i, dst + n, last);
					std::copy(src + i, src + n, last_src);
					if(cover) std::copy(cover + i, cover + n, last_cover);

					four(last, last_src, cover ? last_cover : nullptr);
					std::copy_n(last, n - i, dst + i);
				}

				void blend_row(uint32_t* dst, int n, const rgba* src, const float* cover, primitive_blend mode)
				{
					const __m128 one = _mm_set1_ps(1);
					const bool over = mode == primitive_blend::source_over;

					for(int i = 0; i < n; ++i)
					{
						if(cover[i] <= 0) continue;

						const __m128 s = _mm_loadu_ps(&src[i].r);
						if(over && cover[i] >= 1 && src[i].a >= 1)
						{
							dst[i] = store(s);
							continue;
						}

						// the result where the cover is whole
						const __m128 d = load(dst[i]);
						__m128 whole = s;

						switch(mode)
						{
						case primitive_blend::copy:
							break;
						case primitive_blend::add:
							whole = _mm_add_ps(s, d);
							break;
						case primitive_blend::min:
							whole = _mm_min_ps(s, d);
							break;
						case primitive_blend::max:
							whole = _mm_max_ps(s, d);
							break;
						default:
							whole = _mm_add_ps(s, _mm_mul_ps(d, _mm_sub_ps(one, alphas(s))));
							break;
						}

						dst[i] = store(_mm_add_ps(d, _mm_mul_ps(_mm_sub_ps(whole, d), _mm_set1_ps(cover[i]))));
					}
				}

				void blend_pixels(uint32_t* dst, int n, const uint32_t* src, const float* cover)
				{
					const __m128 one = _mm_set1_ps(1);
					for(int i = 0; i < n; ++i)
					{
						if(src[i] == 0 || cover[i] <= 0) continue;

						if(cover[i] >= 1 && (src[i] >> 24) == 255)
						{
							dst[i] = src[i];
							continue;
						}

						const __m128 s = _mm_mul_ps(load(src[i]), _mm_set1_ps(cover[i]));
						dst[i] = store(_mm_add_ps(s, _mm_mul_ps(load(dst[i]), _mm_sub_ps(one, alphas(s)))));
					}
				}

				namespace
				{
					// Porter-Duff: out = s * (s0 + s1 * da) + d * (d0 + d1 * sa)
					struct factors
					{
							float s0 = 1;
							float s1 = 0;
							float d0 = 1;
							float d1 = -1;
					};

					factors factors_of(composite mode)
					{
						switch(mode)
						{
						case composite::destination_over:
							return {1, -1, 1, 0};
						case composite::source_in:
							return {0, 1, 0, 0};
						case composite::destination_in:
							return {0, 0, 0, 1};
						case composite::source_out:
							return {1, -1, 0, 0};
						case composite::destination_out:
							return {0, 0, 1, -1};
						case composite::source_atop:
							return {0, 1, 1, -1};
						case composite::destination_atop:
							return {1, -1, 0, 1};
						case composite::xor_:
							return {1, -1, 1, -1};
						case composite::plus:
							return {1, 0, 1, 0};
						case composite::source_copy:
						case composite::bounded_source_copy:
							return {1, 0, 0, 0};
						default:
							return {};
						}
					}
				} // namespace

				void composite_row(uint32_t* dst, int n, const rgba* src, composite mode)
				{
					if(mode == composite::mask_invert)
					{
						// the destination's colour inverted, times the source's colour, where the source covers it
						for(int i = 0; i < n; ++i)
						{
							const rgba& s = src[i];
							const rgba d = unpack(dst[i]);
							const float keep = 1 - s.a;

							dst[i] =
								pack({d.r * keep + (d.a - d.r) * s.r, d.g * keep + (d.a - d.g) * s.g, d.b * keep + (d.a - d.b) * s.b, d.a});
						}

						return;
					}

					const factors f = factors_of(mode);
					const __m128 s0 = _mm_set1_ps(f.s0);
					const __m128 s1 = _mm_set1_ps(f.s1);
					const __m128 d0 = _mm_set1_ps(f.d0);
					const __m128 d1 = _mm_set1_ps(f.d1);

					for(int i = 0; i < n; ++i)
					{
						const __m128 s = _mm_loadu_ps(&src[i].r);
						const __m128 d = load(dst[i]);
						const __m128 from_source = _mm_mul_ps(s, _mm_add_ps(s0, _mm_mul_ps(s1, alphas(d))));
						const __m128 from_dest = _mm_mul_ps(d, _mm_add_ps(d0, _mm_mul_ps(d1, alphas(s))));

						dst[i] = store(_mm_add_ps(from_source, from_dest));
					}
				}
			} // namespace cpu
		} // namespace draw
	} // namespace display
} // namespace yurba
