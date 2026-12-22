#pragma once

#include <emmintrin.h>

#include <cstdint>

namespace yurba
{
	namespace display
	{
		namespace draw
		{
			namespace cpu
			{
				// a BGRA pixel as r, g, b, a in 0..1
				inline __m128 load(uint32_t p)
				{
					const __m128i zero = _mm_setzero_si128();
					const __m128i bytes = _mm_cvtsi32_si128(static_cast<int>(p));
					const __m128i v = _mm_unpacklo_epi16(_mm_unpacklo_epi8(bytes, zero), zero);
					return _mm_mul_ps(_mm_cvtepi32_ps(_mm_shuffle_epi32(v, _MM_SHUFFLE(3, 0, 1, 2))), _mm_set1_ps(1.0f / 255));
				}

				// rounded, and clamped to 0..1
				inline uint32_t store(__m128 c)
				{
					const __m128 scaled = _mm_mul_ps(_mm_min_ps(_mm_max_ps(c, _mm_setzero_ps()), _mm_set1_ps(1)), _mm_set1_ps(255));
					const __m128i v = _mm_shuffle_epi32(_mm_cvtps_epi32(scaled), _MM_SHUFFLE(3, 0, 1, 2));
					const __m128i words = _mm_packs_epi32(v, v);
					return static_cast<uint32_t>(_mm_cvtsi128_si32(_mm_packus_epi16(words, words)));
				}

				// SSE2 has no floor, and the library's is a call
				inline int whole_floor(float v)
				{
					const int i = static_cast<int>(v);
					return i - (static_cast<float>(i) > v ? 1 : 0);
				}

				inline __m128 alphas(__m128 c)
				{
					return _mm_shuffle_ps(c, c, _MM_SHUFFLE(3, 3, 3, 3));
				}

				inline float alpha_of(__m128 c)
				{
					return _mm_cvtss_f32(alphas(c));
				}

				inline __m128 with_alpha(__m128 c, float alpha)
				{
					const __m128 colors = _mm_castsi128_ps(_mm_setr_epi32(-1, -1, -1, 0));
					return _mm_or_ps(_mm_and_ps(c, colors), _mm_setr_ps(0, 0, 0, alpha));
				}

				// four premultiplied pixels times the alphas of four others
				inline __m128i masked_pixels(__m128i pixels, __m128i masks)
				{
					const auto half = [](__m128i p, __m128i m)
					{
						const __m128i a = _mm_shufflehi_epi16(_mm_shufflelo_epi16(m, 0xff), 0xff);
						const __m128i v = _mm_mulhi_epu16(p, a);
						// over 257, rounded
						return _mm_srli_epi16(_mm_add_epi16(_mm_sub_epi16(v, _mm_srli_epi16(v, 8)), _mm_set1_epi16(128)), 8);
					};

					return _mm_packus_epi16(half(_mm_unpacklo_epi8(pixels, pixels), _mm_unpacklo_epi8(masks, masks)),
					                        half(_mm_unpackhi_epi8(pixels, pixels), _mm_unpackhi_epi8(masks, masks)));
				}
			} // namespace cpu
		} // namespace draw
	} // namespace display
} // namespace yurba
