#include "shadow_cache.h"
#include "shared.h"
#include "../box_shadow.h"
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <mutex>
#include <string>
#include <unordered_map>

namespace yurba
{
	namespace display
	{
		namespace draw
		{
			namespace d2d
			{
				namespace
				{
					using shared = display::d2d::shared;

					// device px
					constexpr uint64_t k_budget = 8192ull * 1024;
					constexpr uint64_t k_max_pixels = 2048ull * 1024;
					constexpr uint64_t k_idle_ms = 3000;

					// the boxes are relative to the area; compared as bytes
					struct shadow_key
					{
							rounded_box shape;
							rounded_box box;
							float sigma;
							float scale_x;
							float scale_y;
							float phase_x;
							float phase_y;
							color c;
							uint32_t inset;
					};

					static_assert(sizeof(shadow_key) == 2 * sizeof(rounded_box) + 5 * sizeof(float) + sizeof(color) + sizeof(uint32_t));

					// the shadow's bitmap in the target, device px; the phase is in 1/8
					struct place
					{
							float left = 0;
							float top = 0;
							uint32_t w = 0;
							uint32_t h = 0;
							float phase_x = 0;
							float phase_y = 0;
					};

					struct entry
					{
							bitmap_ptr bitmap;
							uint64_t pixels = 0;
							uint64_t generation = 0;
							uint64_t used = 0;
					};

					using shadow_map = std::unordered_map<std::string, entry>;

					std::mutex g_lock;
					// never destroyed: at exit the device may go first
					shadow_map& g_shadows = *new shadow_map;
					uint64_t g_pixels = 0;
					uint64_t g_trimmed = 0;

					// YURBA_DRAW_SHADOW_CACHE=0 draws every shadow anew
					bool enabled()
					{
						static const bool on = []
						{
							const char* v = std::getenv("YURBA_DRAW_SHADOW_CACHE");
							return !v || *v != '0';
						}();

						return on;
					}

					place place_of(const rect& full)
					{
						place at;
						at.left = std::floor(full.left);
						at.top = std::floor(full.top);
						at.w = static_cast<uint32_t>(std::ceil(full.right - at.left)) + 1;
						at.h = static_cast<uint32_t>(std::ceil(full.bottom - at.top)) + 1;
						at.phase_x = std::round((full.left - at.left) * 8) / 8;
						at.phase_y = std::round((full.top - at.top) * 8) / 8;
						return at;
					}

					rounded_box moved(const rounded_box& b, float dx, float dy)
					{
						rounded_box ret = b;
						ret.r = {b.r.left + dx, b.r.top + dy, b.r.right + dx, b.r.bottom + dy};
						return ret;
					}

					std::string key_of(const box_shadow& s, const matrix& m, const rect& area, const place& at)
					{
						shadow_key k = {};
						k.shape = moved(s.shape, -area.left, -area.top);
						k.box = moved(s.box, -area.left, -area.top);
						k.sigma = s.sigma;
						k.scale_x = m.m11;
						k.scale_y = m.m22;
						k.phase_x = at.phase_x;
						k.phase_y = at.phase_y;
						k.c = s.c;
						k.inset = s.inset;

						return std::string(reinterpret_cast<const char*>(&k), sizeof(k));
					}

					void drop(shadow_map::iterator it)
					{
						g_pixels -= it->second.pixels;
						g_shadows.erase(it);
					}

					void trim_locked(uint64_t now, uint64_t unused_ms)
					{
						g_trimmed = now;

						const uint64_t generation = shared::get().generation();
						for(auto it = g_shadows.begin(); it != g_shadows.end();)
						{
							const auto next = std::next(it);
							if(now - it->second.used >= unused_ms || it->second.generation != generation) drop(it);

							it = next;
						}
					}

					bitmap_ptr find(const std::string& key, uint64_t generation)
					{
						std::lock_guard<std::mutex> guard(g_lock);

						const uint64_t now = GetTickCount64();
						if(now - g_trimmed > 1000) trim_locked(now, k_idle_ms);

						const auto it = g_shadows.find(key);
						if(it == g_shadows.end() || it->second.generation != generation) return nullptr;

						it->second.used = now;
						return it->second.bitmap;
					}

					void keep(std::string key, const bitmap_ptr& bitmap, uint64_t generation)
					{
						std::lock_guard<std::mutex> guard(g_lock);

						// another thread may have made it too, or it is a lost device's
						if(const auto it = g_shadows.find(key); it != g_shadows.end()) drop(it);

						entry e;
						e.bitmap = bitmap;
						e.pixels = static_cast<uint64_t>(bitmap->width()) * bitmap->height();
						e.generation = generation;
						e.used = GetTickCount64();

						while(!g_shadows.empty() && g_pixels + e.pixels > k_budget)
						{
							drop(std::min_element(g_shadows.begin(), g_shadows.end(),
							                      [](const auto& a, const auto& b) { return a.second.used < b.second.used; }));
						}

						g_pixels += e.pixels;
						g_shadows.emplace(std::move(key), std::move(e));
					}

					bitmap_ptr make(context& c, const box_shadow& s, const rect& area, const matrix& scale, const place& at)
					{
						bitmap_options options;
						options.target = true;

						const bitmap_ptr caster = c.create_bitmap(at.w, at.h, options);
						const bitmap_ptr ret = c.create_bitmap(at.w, at.h, options);
						const effect_ptr blurred = c.create_effect(effect::kind::shadow);
						if(!caster || !ret || !blurred) return nullptr;

						const shadow_outline outline = outline_of(s);
						const matrix m = matrix::translation(-area.left, -area.top) * scale * matrix::translation(at.phase_x, at.phase_y);

						c.set_target(caster.get());
						c.begin_draw();
						c.set_transform(m);
						c.clear({0, 0, 0, 0});
						c.fill_path(outline.caster, paint::of({0, 0, 0, 1}));

						c.set_target(ret.get());
						// the effect reads the caster
						c.flush();

						blurred->set_input(0, caster.get());
						blurred->set_blur(s.sigma * scale.m11);
						blurred->set_shadow_color(s.c);

						layer clip;
						clip.mask = &outline.shown;
						c.clear({0, 0, 0, 0});
						c.push_layer(clip);
						c.set_transform({});
						c.draw_image(*blurred);
						c.pop_layer();

						const bool ok = c.end_draw();
						c.set_target(nullptr);
						return ok ? ret : nullptr;
					}
				} // namespace

				bool draw_kept_shadow(context& c, const box_shadow& s, const rect& visible, const std::function<context*()>& idle)
				{
					const matrix m = c.transform();
					if(!enabled() || s.sigma < 0.25f || !m.axis_aligned() || m.m11 <= 0 || m.m22 <= 0) return false;

					// a software target's context (generation 0) has a device of its own
					const uint64_t generation = c.generation();
					if(!generation || generation != shared::get().generation()) return false;

					const rect area = reach_of(s);
					const place at = place_of(m.bounds(area));
					const uint32_t max_size = shared::get().max_bitmap_size();
					if(static_cast<uint64_t>(at.w) * at.h > k_max_pixels || at.w > max_size || at.h > max_size) return false;

					const rect dst = {at.left, at.top, at.left + at.w, at.top + at.h};
					if(intersect(dst, visible).empty()) return true;

					std::string key = key_of(s, m, area, at);
					bitmap_ptr bitmap = find(key, generation);
					if(!bitmap)
					{
						context* other = idle();
						if(other) bitmap = make(*other, s, area, matrix::scale(m.m11, m.m22), at);
						if(!bitmap) return false;

						keep(std::move(key), bitmap, generation);
					}

					const rect all = {0, 0, static_cast<float>(at.w), static_cast<float>(at.h)};
					c.set_transform({});
					c.draw_bitmap(*bitmap, dst, 1, interpolation::nearest, &all);
					c.set_transform(m);
					return true;
				}

				void trim_shadows(uint32_t unused_ms)
				{
					std::lock_guard<std::mutex> guard(g_lock);
					trim_locked(GetTickCount64(), unused_ms);
				}
			} // namespace d2d
		} // namespace draw
	} // namespace display
} // namespace yurba
