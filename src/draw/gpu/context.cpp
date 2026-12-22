#include "context.h"
#include "../bounds.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <string>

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
					// calls that drew nothing, by what and why, printed at exit
					struct refusal_log
					{
							std::mutex lock;
							std::map<std::string, uint64_t> counts;

							~refusal_log()
							{
								for(const auto& [what, n] : counts)
									std::fprintf(stderr, "draw gpu refused: %8llu %s\n", static_cast<unsigned long long>(n), what.c_str());
							}
					};

					refusal_log* log_of()
					{
						static const bool on = std::getenv("YURBA_DRAW_LOG") != nullptr;
						static refusal_log log;
						return on ? &log : nullptr;
					}

					// what the frame constants tell the shader about the primitive blend
					uint32_t shader_blend(primitive_blend b)
					{
						switch(b)
						{
						case primitive_blend::copy:
							return 1;
						case primitive_blend::min:
							return 2;
						default:
							return 0;
						}
					}
				} // namespace

				gpu_context::gpu_context(dg::api api, point origin) : m_api(api), m_origin(origin)
				{
					m_generation = shared::get().generation();
					set_transform({});
				}

				void gpu_context::refused(const char* what)
				{
					if(refusal_log* log = log_of())
					{
						std::string key = what;
						if(m_why) key += std::string(", ") + m_why;

						std::lock_guard<std::mutex> guard(log->lock);
						++log->counts[key];
					}

					m_why = nullptr;
				}

				gpu_context::~gpu_context()
				{
					pending::remove(this);
					draw::device_lock lock;
					m_ramp.reset();
					m_spent_layers.clear();
					m_filters.clear();
				}

				bool gpu_context::end_draw()
				{
					flush_gpu();
					m_drawing = false;

					// another thread may have lost the device meanwhile
					return m_generation == shared::get().generation();
				}

				void gpu_context::clear(const color& c)
				{
					if(!usable())
					{
						refused("clear");
						return;
					}

					rect area = {0, 0, static_cast<float>(m_target->width()), static_cast<float>(m_target->height())};
					if(const rect* r = current_clip())
					{
						area = {std::max(area.left, std::round(r->left)), std::max(area.top, std::round(r->top)),
						        std::min(area.right, std::round(r->right)), std::min(area.bottom, std::round(r->bottom))};
					}

					if(area.empty()) return;

					// whole pixels: the copy pass replaces what is there, so an edge can't be partly covered
					instance& i = add(nullptr, false, true);
					set_rect(i, area);
					set_identity(i);
					premultiplied(c, 1, i.color);
					i.clip[0] = area.left;
					i.clip[1] = area.top;
					i.clip[2] = area.right;
					i.clip[3] = area.bottom;
				}

				void gpu_context::push_clip(const rect& r, bool aliased)
				{
					// Direct2D clips to the bounds of the transformed rectangle
					rect d = m_transform.bounds(r);

					if(aliased) d = {std::round(d.left), std::round(d.top), std::round(d.right), std::round(d.bottom)};

					if(const rect* o = current_clip())
					{
						d = {std::max(d.left, o->left), std::max(d.top, o->top), std::min(d.right, o->right),
						     std::min(d.bottom, o->bottom)};
					}

					clip c;
					c.area = d;
					c.target = m_target.get();
					m_clips.push_back(c);
				}

				void gpu_context::pop_clip()
				{
					if(!m_clips.empty()) m_clips.pop_back();
				}

				bitmap_ptr gpu_context::create_bitmap(uint32_t width, uint32_t height, const bitmap_options& o, const void* pixels,
				                                      uint32_t pitch)
				{
					return make_bitmap(current(m_api, m_generation), width, height, o, pixels, pitch);
				}

				bitmap_ptr gpu_context::create_drawn_bitmap(uint32_t width, uint32_t height, const std::function<void(context&)>& draw)
				{
					return drawn_bitmap(width, height, {}, draw);
				}

				bitmap_ptr gpu_context::drawn_bitmap(uint32_t width, uint32_t height, point origin,
				                                     const std::function<void(context&)>& draw)
				{
					// what draw uses as drawn so far
					flush_gpu();

					bitmap_options o;
					o.target = true;
					bitmap_ptr out = create_bitmap(width, height, o, nullptr, 0);
					if(!out) return nullptr;

					gpu_context c(m_api, origin);
					c.set_target(out.get());
					c.begin_draw();
					draw(c);

					const bool ok = c.end_draw();
					c.set_target(nullptr);
					return ok ? out : nullptr;
				}

				bitmap_ptr gpu_context::create_bitmap(ID3D11Texture2D* texture, const bitmap_options& o)
				{
					std::shared_ptr<backend> b = texture ? current(m_api, m_generation) : nullptr;
					texture_ptr t = b ? b->adopt(texture, o.target && o.overwritten) : nullptr;
					return t ? std::make_shared<gpu_bitmap>(std::move(b), std::move(t), o.mode) : nullptr;
				}

				std::shared_ptr<image> gpu_context::record(const std::function<void(context&)>& draw)
				{
					flush_gpu();

					const auto extent = [](image& i)
					{
						if(auto* b = dynamic_cast<bitmap*>(&i))
							return rect{0, 0, static_cast<float>(b->width()), static_cast<float>(b->height())};

						if(auto* r = dynamic_cast<gpu_recording*>(&i); r && r->pixels)
						{
							return rect{static_cast<float>(r->x), static_cast<float>(r->y), static_cast<float>(r->x + r->pixels->width()),
							            static_cast<float>(r->y + r->pixels->height())};
						}

						// an effect may reach anywhere
						return rect::infinite();
					};

					bounds_context b(*this, extent);
					draw(b);

					auto out = std::make_shared<gpu_recording>();
					const rect r = b.reached();
					if(r.empty()) return out;

					const int x = static_cast<int>(std::floor(std::max(r.left, -16384.0f)));
					const int y = static_cast<int>(std::floor(std::max(r.top, -16384.0f)));
					const int w = static_cast<int>(std::ceil(std::min(r.right, 16384.0f))) - x;
					const int h = static_cast<int>(std::ceil(std::min(r.bottom, 16384.0f))) - y;
					if(w <= 0 || h <= 0 || w > 16384 || h > 16384) return out;

					const point origin = {static_cast<float>(x), static_cast<float>(y)};
					out->pixels = drawn_bitmap(static_cast<uint32_t>(w), static_cast<uint32_t>(h), origin, draw);
					out->x = x;
					out->y = y;
					return out;
				}

				const rect* gpu_context::current_clip() const
				{
					for(auto it = m_clips.rbegin(); it != m_clips.rend(); ++it)
					{
						if(it->target == m_target.get()) return &it->area;
					}

					return nullptr;
				}

				bool gpu_context::usable()
				{
					if(!m_target) m_why = "no target";
					if(!m_drawing) m_why = "outside begin_draw";

					return m_drawing && m_target;
				}

				instance& gpu_context::add(gpu_texture* texture, bool nearest, bool copy)
				{
					if(m_batch.size() >= k_batch_limit) flush_gpu();
					if(m_batch.empty()) pending::add(this);

					blending blend = m_run_blend;
					if(blend == blending::over && m_blend == primitive_blend::add) blend = blending::add;
					if(blend == blending::over && m_blend == primitive_blend::min) blend = blending::min;
					if(blend == blending::over && m_blend == primitive_blend::max) blend = blending::max;
					if(copy) blend = blending::copy;

					const bool same = !m_runs.empty() && m_runs.back().texture.get() == texture && m_runs.back().nearest == nearest &&
					                  m_runs.back().blend == blend;
					if(!same)
					{
						run r;
						r.first = static_cast<uint32_t>(m_batch.size());
						if(texture) r.texture = texture->shared_from_this();
						r.nearest = nearest;
						r.blend = blend;
						m_runs.push_back(std::move(r));
					}

					++m_runs.back().count;

					instance& i = m_batch.emplace_back();
					std::memset(&i, 0, sizeof(i));

					const rect* r = current_clip();
					const rect c = r ? *r : rect{-k_far, -k_far, k_far, k_far};
					i.clip[0] = c.left;
					i.clip[1] = c.top;
					i.clip[2] = c.right;
					i.clip[3] = c.bottom;
					return i;
				}

				void gpu_context::set_transform(instance& i) const
				{
					i.m[0] = m_transform.m11;
					i.m[1] = m_transform.m12;
					i.m[2] = m_transform.m21;
					i.m[3] = m_transform.m22;
					i.t[0] = m_transform.dx;
					i.t[1] = m_transform.dy;
				}

				void gpu_context::flush_gpu()
				{
					pending::remove(this);
					if(m_batch.empty()) return;

					draw::device_lock lock;
					std::shared_ptr<backend> b = current(m_api, m_generation);
					if(b && m_target)
					{
						plan(b->planned);
						render(b);
					}

					if(b)
					{
						m_filters.drawn(*b);
						for(texture_ptr& t : m_spent_layers)
							b->keep(std::move(t));
					}

					m_spent_layers.clear();
					m_planned_runs.clear();
					m_batch.clear();
					m_runs.clear();
					m_strip_x = 0;
					m_strip_y = 0;

					// the largest gradient wouldn't fit: the next ones start over
					if(m_ramp_used + k_max_stops / k_row_stops > k_ramp_rows)
					{
						m_ramp_rows.clear();
						m_ramp_used = 0;
					}
				}

				std::shared_ptr<backend> gpu_context::device_for_filters()
				{
					flush_gpu();
					return current(m_api, m_generation);
				}

				void gpu_context::render(const std::shared_ptr<backend>& owner)
				{
					backend& b = *owner;
					backend::scope scope(b);
					dg::commands& cmd = b.dev->cmd();

					if(!m_ramp || m_ramp_owner != owner)
					{
						m_ramp.reset();
						m_ramp_owner = owner;

						dg::texture_desc rd;
						rd.fmt = dg::format::rgba32_float;
						rd.width = k_ramp_width;
						rd.height = k_ramp_rows;
						m_ramp = b.dev->create_texture(rd);

						// rows written on the old device are gone; this batch's earlier gradients are wrong for one frame
						m_ramp_rows.clear();
						m_ramp_used = 0;
					}

					if(!b.strips)
					{
						dg::texture_desc sd;
						sd.fmt = dg::format::r8_unorm;
						sd.width = k_strip_width;
						sd.height = k_strip_height;
						b.strips = b.dev->create_texture(sd);
					}

					const int strip_rows = m_strip_x > 0 ? m_strip_y + raster::k_rows : m_strip_y;
					if(b.strips && strip_rows > 0)
						cmd.write_texture(*b.strips, 0, 0, {0, 0, 0, k_strip_width, static_cast<uint32_t>(strip_rows), 1},
						                  m_strip_pixels.data(), k_strip_width);

					for(const auto& [row, pixels] : m_ramp_writes)
						if(m_ramp) cmd.write_texture(*m_ramp, 0, 0, {0, row, 0, k_ramp_width, 1, 1}, pixels.data(), k_ramp_width * 16);

					m_ramp_writes.clear();

					// shared textures are taken before anything is recorded with them
					dg::texture* target = b.use(m_target.get(), true);
					for(const run& r : m_planned_runs)
						b.use(r.texture.get());

					const uint64_t bytes = b.planned.size() * sizeof(instance);
					if(!b.instances || b.instances_size < bytes)
					{
						b.instances_size = std::max<uint64_t>(bytes * 2, 64 * 1024);
						b.instances = b.dev->create_buffer({b.instances_size, dg::buffer_vertex});
					}

					if(target && b.instances && !b.planned.empty())
					{
						cmd.write_buffer(*b.instances, 0, b.planned.data(), bytes);

						dg::targets t;
						t.color[0].tex = target;
						t.count = 1;
						cmd.set_targets(t);

						const float w = static_cast<float>(target->desc().width);
						const float h = static_cast<float>(target->desc().height);
						cmd.set_viewport({0, 0, w, h, 0, 1});

						const text_params& tp = system_text_params();
						float frame[12] = {w, h, tp.cleartype_contrast, tp.grayscale_contrast};
						std::memcpy(&frame[4], tp.gamma_curve, sizeof(tp.gamma_curve));
						const uint32_t blend = shader_blend(m_blend);
						std::memcpy(&frame[8], &blend, sizeof(blend));

						cmd.set_constants(0, frame, sizeof(frame));
						cmd.set_vertex_buffer(0, b.instances.get());
						cmd.set_texture(1, m_ramp.get(), nullptr);
						cmd.set_texture(2, b.strips.get(), nullptr);

						for(const run& r : m_planned_runs)
						{
							dg::texture* source = b.use(r.texture.get());
							cmd.set_texture(0, source, r.nearest ? b.nearest : b.linear);
							cmd.set_pipeline(b.pipeline(static_cast<uint32_t>(r.blend)));
							cmd.draw(4, r.count, 0, r.first);
						}

						cmd.set_texture(0, nullptr, nullptr);
						cmd.set_texture(1, nullptr, nullptr);
						cmd.set_texture(2, nullptr, nullptr);
					}

					b.worked(static_cast<uint32_t>(m_planned_runs.size()), bytes + uint64_t(k_strip_width) * strip_rows);
				}
			} // namespace gpu_backend
		} // namespace draw
	} // namespace display
} // namespace yurba
