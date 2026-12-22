#include "context.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>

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
					// a smaller quad isn't worth a pipeline change
					constexpr float k_small = 1024;
					// a hole or an inside smaller than this isn't worth four more quads
					constexpr float k_split = 64 * 64;
					// opaque quads kept to look for what they hide
					constexpr size_t k_covers = 8;

					// pixels sent to the GPU and what of them an opaque quad drawn later hides, printed at exit
					struct overdraw_log
					{
							double drawn = 0;
							double plain = 0;
							double culled = 0;
							double hidden = 0;

							~overdraw_log()
							{
								std::fprintf(stderr,
								             "draw gpu pixels: %.0f M drawn, %.0f M of them plain; hidden: %.0f M skipped, %.0f M drawn\n",
								             drawn / 1e6, plain / 1e6, culled / 1e6, hidden / 1e6);
							}
					};

					overdraw_log* log_of()
					{
						static const bool on = std::getenv("YURBA_DRAW_LOG") != nullptr;
						if(!on) return nullptr;

						static overdraw_log log;
						return &log;
					}

					bool whole(float v)
					{
						return std::abs(v - std::round(v)) < 1e-3f;
					}

					float size_of(const rect& r)
					{
						return r.empty() ? 0 : (r.right - r.left) * (r.bottom - r.top);
					}

					rect common(const rect& a, const rect& b)
					{
						return {std::max(a.left, b.left), std::max(a.top, b.top), std::min(a.right, b.right), std::min(a.bottom, b.bottom)};
					}

					bool upright(const instance& i)
					{
						return i.m[1] == 0 && i.m[2] == 0 && i.m[0] > 0 && i.m[3] > 0;
					}

					rect clip_of(const instance& i)
					{
						return {i.clip[0], i.clip[1], i.clip[2], i.clip[3]};
					}

					// r of i's space in device pixels, i upright
					rect device_rect(const instance& i, float left, float top, float right, float bottom)
					{
						return {left * i.m[0] + i.t[0], top * i.m[3] + i.t[1], right * i.m[0] + i.t[0], bottom * i.m[3] + i.t[1]};
					}

					// the pixels i may change
					rect reach(const instance& i, const rect& target)
					{
						const matrix m = {i.m[0], i.m[1], i.m[2], i.m[3], i.t[0], i.t[1]};
						const float w = i.s[0] * 0.5f;
						rect r = m.bounds({i.rect[0] - w, i.rect[1] - w, i.rect[2] + w, i.rect[3] + w});
						r = {r.left - 1, r.top - 1, r.right + 1, r.bottom + 1};
						r = common(common(r, clip_of(i)), target);

						return {std::floor(r.left), std::floor(r.top), std::ceil(r.right), std::ceil(r.bottom)};
					}

					// i as a quad of plain.hlsl, if it fills whole pixels in one colour or with a bitmap
					bool to_plain(instance& i, const rect& target, bool copy, bool& opaque)
					{
						const uint32_t flags = static_cast<uint32_t>(i.s[1]);
						const uint32_t paint = flags & k_paint_bitmap;
						constexpr uint32_t k_taken = k_paint_bitmap | k_alpha_ignore | k_alpha_straight | k_path | k_path_span;
						if((flags & ~k_taken) || (paint && paint != k_paint_bitmap)) return false;
						if((flags & k_path) && !(flags & k_path_span)) return false;
						if(!upright(i) || (i.t[2] > 0 && i.t[3] > 0)) return false;

						const rect d = device_rect(i, i.rect[0], i.rect[1], i.rect[2], i.rect[3]);
						if(d.empty()) return false;

						rect r = common(common(d, clip_of(i)), target);
						if(r.empty())
						{
							// nothing of it shows
							i.rect[0] = i.rect[1] = i.rect[2] = i.rect[3] = 0;
							return true;
						}

						if(!whole(r.left) || !whole(r.top) || !whole(r.right) || !whole(r.bottom)) return false;

						r = {std::round(r.left), std::round(r.top), std::round(r.right), std::round(r.bottom)};
						if(paint)
						{
							const float u = (i.p0[2] - i.p0[0]) / (d.right - d.left);
							const float v = (i.p0[3] - i.p0[1]) / (d.bottom - d.top);
							const float left = i.p0[0];
							const float top = i.p0[1];
							i.p0[0] = left + (r.left - d.left) * u;
							i.p0[1] = top + (r.top - d.top) * v;
							i.p0[2] = left + (r.right - d.left) * u;
							i.p0[3] = top + (r.bottom - d.top) * v;
						}

						opaque = copy || (i.color[3] >= 1 && (!paint || (flags & k_alpha_ignore)));
						i.rect[0] = r.left;
						i.rect[1] = r.top;
						i.rect[2] = r.right;
						i.rect[3] = r.bottom;
						return true;
					}

					// The whole pixels inside an upright shape that its edges don't reach: filled evenly, or empty in a stroke and
					// in a shadow's hole.
					rect inside_of(const instance& i, bool& hollow)
					{
						const uint32_t flags = static_cast<uint32_t>(i.s[1]);
						hollow = false;
						if(!upright(i)) return {};

						rect r;
						if(flags & k_shadow)
						{
							if(flags & k_shadow_inset) return {};

							hollow = true;
							const float ry = std::max({i.box_ry[0], i.box_ry[1], i.box_ry[2], i.box_ry[3], 0.0f});
							r = device_rect(i, i.box[0], i.box[1] + ry, i.box[2], i.box[3] - ry);
						}
						else if(flags & (k_path | k_glyph | k_glyph_cleartype))
						{
							return {};
						}
						else
						{
							hollow = (flags & k_flag_stroke) != 0;
							const float w = hollow ? i.s[0] * 0.5f : 0;
							const float ry = i.t[2] > 0 && i.t[3] > 0 ? i.t[3] : 0;
							r = device_rect(i, i.rect[0] + w, i.rect[1] + std::max(w, ry), i.rect[2] - w, i.rect[3] - std::max(w, ry));
						}

						return {std::ceil(r.left) + 1, std::ceil(r.top) + 1, std::floor(r.right) - 1, std::floor(r.bottom) - 1};
					}
				} // namespace

				void gpu_context::put(const instance& i, const run& r, blending blend)
				{
					const uint32_t flags = static_cast<uint32_t>(i.s[1]);
					const bool textured = (flags & k_paint_bitmap) == k_paint_bitmap || (flags & (k_glyph | k_glyph_cleartype));

					if(!m_planned_runs.empty())
					{
						run& last = m_planned_runs.back();
						const bool fits = !textured || !last.texture || (last.texture == r.texture && last.nearest == r.nearest);
						if(last.blend == blend && fits)
						{
							if(textured && !last.texture)
							{
								last.texture = r.texture;
								last.nearest = r.nearest;
							}

							++last.count;
							m_planned->push_back(i);
							return;
						}
					}

					run n;
					n.first = static_cast<uint32_t>(m_planned->size());
					n.count = 1;
					n.blend = blend;
					if(textured)
					{
						n.texture = r.texture;
						n.nearest = r.nearest;
					}

					m_planned_runs.push_back(std::move(n));
					m_planned->push_back(i);
				}

				void gpu_context::plan(std::vector<instance>& out)
				{
					m_planned = &out;
					out.clear();
					m_planned_runs.clear();

					const rect target = {0, 0, static_cast<float>(m_target->width()), static_cast<float>(m_target->height())};

					// what a later opaque quad hides isn't drawn
					m_hidden.assign(m_batch.size(), 0);
					std::vector<rect> covers;
					for(size_t k = m_runs.size(); k-- > 0;)
					{
						const run& r = m_runs[k];
						const bool over = r.blend == blending::over && m_blend != primitive_blend::copy;
						const bool copy = r.blend == blending::copy || (r.blend == blending::over && m_blend == primitive_blend::copy);

						for(uint32_t n = r.first + r.count; n-- > r.first;)
						{
							instance i = m_batch[n];
							bool opaque = false;
							const bool plain = (over || copy) && to_plain(i, target, copy, opaque);
							const rect at = plain ? rect{i.rect[0], i.rect[1], i.rect[2], i.rect[3]} : reach(i, target);
							const auto hides = [&](const rect& c)
							{
								return c.left <= at.left && c.top <= at.top && c.right >= at.right && c.bottom >= at.bottom;
							};

							if(at.empty() || std::any_of(covers.begin(), covers.end(), hides))
							{
								m_hidden[n] = 1;
								if(overdraw_log* log = log_of()) log->culled += size_of(at);

								continue;
							}

							if(overdraw_log* log = log_of())
							{
								float most = 0;
								for(const rect& c : covers)
									most = std::max(most, size_of(common(c, at)));

								log->drawn += size_of(at);
								log->hidden += most;
							}

							if(!plain || !opaque || size_of(at) < k_small) continue;

							if(covers.size() < k_covers)
							{
								covers.push_back(at);
								continue;
							}

							const auto least = std::min_element(covers.begin(), covers.end(),
							                                    [](const rect& a, const rect& b) { return size_of(a) < size_of(b); });

							if(size_of(*least) < size_of(at)) *least = at;
						}
					}

					for(const run& r : m_runs)
					{
						const bool copy = r.blend == blending::copy || (r.blend == blending::over && m_blend == primitive_blend::copy);
						for(uint32_t n = r.first; n < r.first + r.count; ++n)
						{
							if(m_hidden[n]) continue;

							const instance& from = m_batch[n];
							if(!copy && r.blend != blending::over)
							{
								put(from, r, r.blend);
								continue;
							}

							instance i = from;
							bool opaque = false;
							if(to_plain(i, target, copy, opaque))
							{
								const float size = size_of({i.rect[0], i.rect[1], i.rect[2], i.rect[3]});
								if(size <= 0) continue;

								if(overdraw_log* log = log_of()) log->plain += size;

								const bool after_plain = !m_planned_runs.empty() && (m_planned_runs.back().blend == blending::plain_over ||
								                                                     m_planned_runs.back().blend == blending::plain_copy);
								if(size >= k_small || after_plain)
									put(i, r, opaque ? blending::plain_copy : blending::plain_over);
								else
									put(from, r, r.blend);

								continue;
							}

							split(from, r, target);
						}
					}
				}

				// a large shape: its inside as a plain quad, or not at all, and its edges as four quads
				void gpu_context::split(const instance& i, const run& r, const rect& target)
				{
					bool hollow = false;
					const rect c = common(clip_of(i), target);
					const rect in =
						common(inside_of(i, hollow), {std::ceil(c.left), std::ceil(c.top), std::floor(c.right), std::floor(c.bottom)});
					if(r.blend != blending::over || size_of(in) < k_split)
					{
						put(i, r, r.blend);
						return;
					}

					const rect bands[4] = {{c.left, c.top, c.right, in.top},
					                       {c.left, in.bottom, c.right, c.bottom},
					                       {c.left, in.top, in.left, in.bottom},
					                       {in.right, in.top, c.right, in.bottom}};
					for(const rect& b : bands)
					{
						if(b.empty()) continue;

						instance part = i;
						part.clip[0] = b.left;
						part.clip[1] = b.top;
						part.clip[2] = b.right;
						part.clip[3] = b.bottom;
						put(part, r, r.blend);
					}

					if(hollow) return;

					instance part = i;
					part.clip[0] = in.left;
					part.clip[1] = in.top;
					part.clip[2] = in.right;
					part.clip[3] = in.bottom;
					part.t[2] = part.t[3] = 0;

					instance plain = part;
					bool opaque = false;
					if(to_plain(plain, target, m_blend == primitive_blend::copy, opaque))
					{
						if(overdraw_log* log = log_of()) log->plain += size_of(in);

						put(plain, r, opaque ? blending::plain_copy : blending::plain_over);
						return;
					}

					put(part, r, r.blend);
				}
			} // namespace gpu_backend
		} // namespace draw
	} // namespace display
} // namespace yurba
