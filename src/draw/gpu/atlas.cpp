#include "atlas.h"

#include <yurba/display/draw.h>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace yurba
{
	namespace display
	{
		namespace draw
		{
			namespace gpu_backend
			{
				namespace
				{
					constexpr int k_first_size = 512;
					constexpr int k_max_size = 2048;

					// How Direct2D bends glyph coverage a for a text colour of intensity f (0.25 r + 0.5 g + 0.25 b), per system gamma
					// from 1.0 to 2.2: a + a (1 - a) ((g0 f + g1) a + g2 f + g3). Fitted to Direct2D's own output.
					constexpr float k_gamma_curves[13][4] = {
						{0, 0, 0, 0},
						{0.0084f, -0.0811f, 0.2196f, -0.0830f},
						{0.0249f, -0.1704f, 0.4269f, -0.1451f},
						{0.0227f, -0.2631f, 0.6343f, -0.1983f},
						{0.0464f, -0.3825f, 0.8228f, -0.2387f},
						{0.0888f, -0.5254f, 0.9880f, -0.2609f},
						{0.1108f, -0.6366f, 1.1517f, -0.2959f},
						{0.1171f, -0.7406f, 1.3179f, -0.3217f},
						{0.1349f, -0.8997f, 1.4717f, -0.3254f},
						{0.1508f, -1.0251f, 1.6076f, -0.3348f},
						{0.1667f, -1.1413f, 1.7427f, -0.3525f},
						{0.1741f, -1.2572f, 1.8726f, -0.3586f},
						{0.2084f, -1.3927f, 1.9802f, -0.3585f},
					};

					text_params make_text_params()
					{
						text_params p;
						IDWriteFactory5* dw = shared::get().dwrite();
						ComPtr<IDWriteRenderingParams> base;
						ComPtr<IDWriteRenderingParams1> params;
						if(!dw || FAILED(dw->CreateRenderingParams(&base)) || FAILED(base.As(&params))) return p;

						p.cleartype_contrast = params->GetEnhancedContrast();
						p.grayscale_contrast = params->GetGrayscaleEnhancedContrast();

						const int index = std::clamp(static_cast<int>(params->GetGamma() * 10.0f + 0.5f), 10, 22) - 10;

						for(int k = 0; k < 4; ++k)
							p.gamma_curve[k] = k_gamma_curves[index][k];

						return p;
					}

					text_antialias antialias_of(glyph_atlas::mode m)
					{
						switch(m)
						{
						case glyph_atlas::mode::cleartype:
							return text_antialias::cleartype;
						case glyph_atlas::mode::aliased:
							return text_antialias::aliased;
						default:
							return text_antialias::grayscale;
						}
					}
				} // namespace

				const text_params& system_text_params()
				{
					static const text_params p = make_text_params();
					return p;
				}

				size_t glyph_atlas::key_hash::operator()(const key& k) const
				{
					uint32_t em;
					uint32_t sx;
					uint32_t sy;
					std::memcpy(&em, &k.em, 4);
					std::memcpy(&sx, &k.sx, 4);
					std::memcpy(&sy, &k.sy, 4);

					size_t h = reinterpret_cast<size_t>(k.face);
					for(uint64_t v : {uint64_t(em), uint64_t(sx), uint64_t(sy),
					                  uint64_t(k.glyph) | uint64_t(k.phase_x) << 16 | uint64_t(k.phase_y) << 32 | uint64_t(k.m) << 24})
						h = (h ^ v) * 0x100000001b3ull;

					return h;
				}

				glyph_atlas::~glyph_atlas()
				{
					draw::device_lock lock;
					m_entries.clear();
					m_faces.clear();
					m_texture.reset();
				}

				bool glyph_atlas::make(int size)
				{
					m_entries.clear();
					m_faces.clear();
					m_shelves.clear();
					m_texture.reset();
					m_size = 0;

					// clear, so the spare pixels around glyphs read nothing
					const auto side = static_cast<uint32_t>(size);
					m_texture = m_owner.create(side, side, false, nullptr, 0, true);
					if(!m_texture) return false;

					m_size = size;
					return true;
				}

				bool glyph_atlas::place(int w, int h, int& x, int& y)
				{
					for(shelf& s : m_shelves)
					{
						if(s.h >= h && s.h <= h + h / 4 + 2 && s.x + w <= m_size)
						{
							x = s.x;
							y = s.y;
							s.x += w;
							return true;
						}
					}

					const int top = m_shelves.empty() ? 0 : m_shelves.back().y + m_shelves.back().h;
					const int height = (h + 3) & ~3;
					if(top + height > m_size || w > m_size) return false;

					m_shelves.push_back({top, height, w});
					x = 0;
					y = top;
					return true;
				}

				bool glyph_atlas::draw(const std::vector<key>& keys, const std::vector<size_t>& missing, std::vector<entry>& out)
				{
					for(size_t i : missing)
					{
						const key& k = keys[i];
						if(auto it = m_entries.find(k); it != m_entries.end())
						{
							out[i] = it->second;
							continue;
						}

						const float advance = 0;
						glyph_run run;
						run.face = k.face;
						run.em = k.em;
						run.count = 1;
						run.glyphs = &k.glyph;
						run.advances = &advance;

						// the phase in device pixels: DirectWrite takes the origin through the transform
						const matrix at = {
							k.sx, 0, 0, k.sy, static_cast<float>(k.phase_x) / k_phase_units, static_cast<float>(k.phase_y) / k_phase_units};

						glyph_mask g;
						if(!glyph_coverage(run, {}, at, antialias_of(k.m), g)) return false;

						entry e;
						if(g.width > 0 && g.height > 0)
						{
							// a pixel to spare each way, so the quad's edges read nothing
							e.left = g.x - 1;
							e.top = g.y - 1;
							e.w = g.width + 2;
							e.h = g.height + 2;
							if(!place(e.w, e.h, e.x, e.y)) return false;

							upload(g, e);
						}

						m_faces.try_emplace(k.face, k.face);
						m_entries.emplace(k, e);
						out[i] = e;
					}

					return true;
				}

				void glyph_atlas::upload(const glyph_mask& g, const entry& e)
				{
					std::vector<uint8_t> texels(size_t(e.w) * e.h * 4);
					for(int y = 0; y < g.height; ++y)
					{
						for(int x = 0; x < g.width; ++x)
						{
							uint8_t* t = &texels[(size_t(y + 1) * e.w + x + 1) * 4];
							if(g.cleartype)
							{
								const uint8_t* c = &g.alpha[(size_t(y) * g.width + x) * 3];
								t[0] = c[2];
								t[1] = c[1];
								t[2] = c[0];
								t[3] = static_cast<uint8_t>((c[0] + c[1] + c[2]) / 3);
								continue;
							}

							const uint8_t a = g.alpha[size_t(y) * g.width + x];
							t[0] = a;
							t[1] = a;
							t[2] = a;
							t[3] = a;
						}
					}

					const dg::box box = {static_cast<uint32_t>(e.x), static_cast<uint32_t>(e.y), 0,
					                     static_cast<uint32_t>(e.w), static_cast<uint32_t>(e.h), 1};

					draw::device_lock lock;
					m_owner.dev->cmd().write_texture(m_texture->get(), 0, 0, box, texels.data(), box.width * 4);
				}

				bool glyph_atlas::find(const std::vector<key>& keys, std::vector<entry>& out)
				{
					out.assign(keys.size(), {});
					if(!m_texture && !make(k_first_size)) return false;

					std::vector<size_t> missing;
					for(size_t i = 0; i < keys.size(); ++i)
					{
						auto it = m_entries.find(keys[i]);
						if(it != m_entries.end())
							out[i] = it->second;
						else
							missing.push_back(i);
					}

					if(missing.empty() || draw(keys, missing, out)) return true;

					// full: a fresh texture, larger while it may grow; what was drawn from the old one keeps it alive
					missing.resize(keys.size());
					for(size_t i = 0; i < keys.size(); ++i)
						missing[i] = i;

					return make(std::min(m_size * 2, k_max_size)) && draw(keys, missing, out);
				}
			} // namespace gpu_backend
		} // namespace draw
	} // namespace display
} // namespace yurba
