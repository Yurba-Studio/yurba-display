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
				size_t glyph_cache::key_hash::operator()(const key& k) const
				{
					uint32_t em;
					uint32_t sx;
					uint32_t sy;
					std::memcpy(&em, &k.em, 4);
					std::memcpy(&sx, &k.sx, 4);
					std::memcpy(&sy, &k.sy, 4);

					size_t h = reinterpret_cast<size_t>(k.face);
					const uint64_t rest =
						uint64_t(k.glyph) | uint64_t(k.phase_x) << 16 | uint64_t(k.phase_y) << 32 | uint64_t(k.mode) << 24;
					for(uint64_t v : {uint64_t(em), uint64_t(sx), uint64_t(sy), rest})
						h = (h ^ v) * 0x100000001b3ull;

					return h;
				}

				const glyph_mask* glyph_cache::get(const key& k)
				{
					auto it = m_masks.find(k);
					if(it != m_masks.end()) return &it->second;

					// a page or two of text's glyphs; past that start over
					if(m_masks.size() > 8192)
					{
						m_masks.clear();
						m_faces.clear();
					}

					const float advance = 0;
					glyph_run run;
					run.face = k.face;
					run.em = k.em;
					run.count = 1;
					run.glyphs = &k.glyph;
					run.advances = &advance;

					glyph_mask m;
					// the phase in device pixels: DirectWrite takes the origin through the transform
					const matrix at = {
						k.sx, 0, 0, k.sy, static_cast<float>(k.phase_x) / k_phase_units, static_cast<float>(k.phase_y) / k_phase_units};
					if(!glyph_coverage(run, {}, at, k.mode, m)) return nullptr;

					const auto same = [&](const Microsoft::WRL::ComPtr<IDWriteFontFace>& f)
					{
						return f.Get() == k.face;
					};
					if(std::find_if(m_faces.begin(), m_faces.end(), same) == m_faces.end()) m_faces.emplace_back(k.face);

					return &m_masks.emplace(k, std::move(m)).first->second;
				}

			} // namespace cpu
		} // namespace draw
	} // namespace display
} // namespace yurba
