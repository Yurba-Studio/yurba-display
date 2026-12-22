#include "gpu.h"
#include "context.h"

#include <yurba/display/d3d11.h>

#include <algorithm>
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
					// spare buffer pixels, so a growing window shows the margin colour, not black; YURBA_DISPLAY_SWAP_MARGIN overrides
					uint32_t swap_margin()
					{
						static const uint32_t margin = []
						{
							const char* v = std::getenv("YURBA_DISPLAY_SWAP_MARGIN");
							return v ? static_cast<uint32_t>(std::clamp(std::atoi(v), 0, 1000)) : 160u;
						}();
						return margin;
					}

					// A frame texture drawn by gpu_context, shown through a plain swap chain of the window.
					class gpu_window_surface : public window_surface
					{
						public:
							gpu_window_surface(HWND hwnd, dg::api api) : m_hwnd(hwnd), m_api(api), m_margin(swap_margin()) {}

							~gpu_window_surface() override { release(); }

							bool prepare(uint32_t width, uint32_t height) override;

							bool complete() const override { return m_complete; }

							void set_complete() override { m_complete = true; }

							bitmap_ptr frame() override { return m_frame; }

							uint32_t width() const override { return m_width; }

							uint32_t height() const override { return m_height; }

							context* begin_draw() override;
							bool end_draw() override;
							bool scroll(int dx, int dy) override;
							bool present() override;

							void set_margin_color(const color& c) override { m_margin_color = c; }

							void set_margin(uint32_t px) override { m_margin = px; }

							void release() override;

							void set_overlay(std::function<void(context& c, const bitmap_ptr& frame)> fn) override
							{
								m_overlay = std::move(fn);
							}

						private:
							HWND m_hwnd = nullptr;
							dg::api m_api;
							uint32_t m_margin = 0;
							color m_margin_color = {1, 1, 1, 1};
							uint64_t m_generation = 0;
							bitmap_ptr m_frame;
							bitmap_ptr m_spare;
							uint32_t m_width = 0;
							uint32_t m_height = 0;
							bool m_complete = false;
							// Direct3D 11's swap chain, or the backend's own with the frame under the overlay
							std::unique_ptr<d3d11::surface> m_swap;
							std::shared_ptr<backend> m_owner;
							std::unique_ptr<dg::swap_chain> m_chain;
							bitmap_ptr m_shown;
							uint32_t m_swap_width = 0;
							uint32_t m_swap_height = 0;
							bool m_stretch = false;
							std::unique_ptr<gpu_context> m_context;
							std::function<void(context& c, const bitmap_ptr& frame)> m_overlay;

							bitmap_ptr make_frame(uint32_t width, uint32_t height);
							bool make_swap_chain();
							bool fit_swap_chain();
							bool present_chain();
							void draw_overlay(gpu_context& c);
							gpu_context& context_now();
							void lost();
					};

					bitmap_ptr gpu_window_surface::make_frame(uint32_t width, uint32_t height)
					{
						// opaque, so text uses ClearType
						bitmap_options o;
						o.target = true;
						o.mode = alpha::ignore;
						return make_bitmap(current(m_api, shared::get().generation()), width, height, o, nullptr, 0);
					}

					void gpu_window_surface::release()
					{
						m_context.reset();
						m_shown.reset();

						if(m_chain)
						{
							draw::device_lock lock;
							m_chain.reset();
						}

						m_owner.reset();
						m_frame.reset();
						m_spare.reset();
						m_swap.reset();
						m_swap_width = 0;
						m_swap_height = 0;
						m_complete = false;
					}

					void gpu_window_surface::lost()
					{
						shared::get().device_lost(m_generation);
						release();
					}

					gpu_context& gpu_window_surface::context_now()
					{
						if(!m_context || m_context->generation() != shared::get().generation())
							m_context = std::make_unique<gpu_context>(m_api);

						return *m_context;
					}

					bool gpu_window_surface::prepare(uint32_t width, uint32_t height)
					{
						width = std::max(1u, width);
						height = std::max(1u, height);

						const uint64_t now = shared::get().generation();
						if(m_generation != now)
						{
							release();
							m_generation = now;
						}

						if(m_frame && width == m_width && height == m_height) return true;

						bitmap_ptr frame = make_frame(width, height);
						if(!frame) return false;

						m_spare.reset();
						if(m_frame && m_complete)
						{
							const rect kept = {0, 0, static_cast<float>(std::min(width, m_width)),
							                   static_cast<float>(std::min(height, m_height))};
							frame->copy_from(nullptr, *m_frame, &kept);
						}

						m_frame = frame;
						m_width = width;
						m_height = height;
						m_complete = false;
						return true;
					}

					context* gpu_window_surface::begin_draw()
					{
						if(!m_frame) return nullptr;

						gpu_context& c = context_now();
						c.set_target(m_frame.get());
						c.begin_draw();
						c.set_transform({});
						return &c;
					}

					bool gpu_window_surface::end_draw()
					{
						if(!m_context) return false;

						const bool ok = m_context->end_draw();
						m_context->set_target(nullptr);

						// another thread may have lost the device meanwhile
						if(!ok || m_generation != shared::get().generation())
						{
							release();
							return false;
						}

						return true;
					}

					bool gpu_window_surface::scroll(int dx, int dy)
					{
						if(!m_frame || !m_complete) return false;
						if(std::abs(dx) >= static_cast<int>(m_width) || std::abs(dy) >= static_cast<int>(m_height)) return false;

						if(!m_spare)
						{
							m_spare = make_frame(m_width, m_height);
							if(!m_spare) return false;
						}

						// a texture can't be copied onto itself
						const float sx = static_cast<float>(std::max(0, -dx));
						const float sy = static_cast<float>(std::max(0, -dy));
						const point at = {static_cast<float>(std::max(0, dx)), static_cast<float>(std::max(0, dy))};
						const float w = static_cast<float>(m_width - std::abs(dx));
						const float h = static_cast<float>(m_height - std::abs(dy));
						const rect source = {sx, sy, sx + w, sy + h};

						if(!m_spare->copy_from(&at, *m_frame, &source)) return false;

						std::swap(m_frame, m_spare);
						return true;
					}

					bool gpu_window_surface::make_swap_chain()
					{
						ComPtr<ID3D11Device> d3d = shared::get().d3d_device();
						if(!d3d) return false;

						// the device's frame latency stays as it is; the callers hold the device lock
						auto device = d3d11::device::adopt(d3d.Get(), {}, {}, 0);
						if(!device) return false;

						UINT width = m_width + m_margin;
						UINT height = m_height + m_margin;
						d3d11::fit_swap_size(m_hwnd, m_width, m_height, width, height);

						// drawn whole every frame; buffers larger than the window are not stretched, so they are resized less often
						d3d11::surface_options o;
						o.composition = false;
						o.discard = true;
						o.no_scaling = true;
						m_swap = d3d11::surface::create(device, m_hwnd, static_cast<int>(width), static_cast<int>(height), o);
						if(!m_swap) return false;

						// some drivers lack DXGI_SCALING_NONE: then no spare margin
						m_stretch = m_swap->stretched();
						if(m_stretch && !m_swap->resize(static_cast<int>(m_width), static_cast<int>(m_height)))
						{
							m_swap.reset();
							return false;
						}

						m_swap_width = static_cast<uint32_t>(m_swap->width());
						m_swap_height = static_cast<uint32_t>(m_swap->height());
						return true;
					}

					bool gpu_window_surface::fit_swap_chain()
					{
						if(!m_swap) return make_swap_chain();

						const uint32_t margin = m_stretch ? 0 : m_margin;
						const bool too_small = m_swap_width < m_width || m_swap_height < m_height;
						const bool too_large = m_swap_width > m_width + 2 * margin || m_swap_height > m_height + 2 * margin;
						const bool exact = m_swap_width == m_width && m_swap_height == m_height;
						const bool wrong_size = m_stretch ? !exact : too_small || too_large;
						if(!wrong_size) return true;

						UINT width = m_width + margin;
						UINT height = m_height + margin;
						if(!m_stretch) d3d11::fit_swap_size(m_hwnd, m_width, m_height, width, height);

						if(!m_swap->resize(static_cast<int>(width), static_cast<int>(height)))
						{
							m_swap.reset();
							return make_swap_chain();
						}

						m_swap_width = width;
						m_swap_height = height;
						return true;
					}

					void gpu_window_surface::draw_overlay(gpu_context& c)
					{
						if(!m_overlay) return;

						c.push_clip({0, 0, static_cast<float>(m_width), static_cast<float>(m_height)}, true);
						m_overlay(c, m_frame);
						c.set_transform({});
						c.pop_clip();
					}

					// Direct3D 12 and Vulkan: the frame, with the overlay over a copy of it, into the backend's swap chain
					bool gpu_window_surface::present_chain()
					{
						bitmap_ptr shown = m_frame;
						if(m_overlay)
						{
							if(!m_shown || m_shown->width() != m_width || m_shown->height() != m_height)
								m_shown = make_frame(m_width, m_height);

							if(!m_shown || !m_shown->copy_from(nullptr, *m_frame, nullptr)) return false;

							gpu_context& c = context_now();
							c.set_target(m_shown.get());
							c.begin_draw();
							c.set_transform({});
							draw_overlay(c);

							const bool drawn = c.end_draw();
							c.set_target(nullptr);
							if(!drawn)
							{
								release();
								return false;
							}

							shown = m_shown;
						}
						else
						{
							m_shown.reset();
						}

						draw::device_lock lock;
						if(!m_chain)
						{
							m_owner = current(m_api, m_generation);
							m_chain = m_owner ? m_owner->dev->create_swap_chain(m_hwnd, m_width, m_height, {}) : nullptr;
							if(!m_chain) return false;
						}

						const bool fits = m_chain->width() == m_width && m_chain->height() == m_height;
						if(!fits && !m_chain->resize(m_width, m_height))
						{
							m_chain.reset();
							return false;
						}

						m_chain->copy_from(texture_of(*shown)->get(), false);
						m_owner->dev->submit();
						const present_result presented = m_chain->present(false);
						m_owner->submit();

						if(presented == present_result::lost)
						{
							lost();
							return false;
						}

						return presented == present_result::ok;
					}

					bool gpu_window_surface::present()
					{
						if(!m_frame || !IsWindow(m_hwnd)) return false;

						std::shared_ptr<backend> b = current(m_api, m_generation);
						if(!b) return false;
						if(b->dev->kind() != dg::api::d3d11) return present_chain();
						if(!fit_swap_chain()) return false;

						ID3D11Texture2D* buffer = m_swap->back_buffer();
						if(!buffer) return false;

						// drawn whole: flip buffers keep nothing
						texture_ptr target = b->adopt(buffer);
						if(!target) return false;

						const bitmap_ptr back = std::make_shared<gpu_bitmap>(b, std::move(target), alpha::ignore);
						gpu_context& c = context_now();
						c.set_target(back.get());
						c.begin_draw();
						c.set_transform({});

						if(!m_stretch && (m_swap_width > m_width || m_swap_height > m_height)) c.clear(m_margin_color);

						const rect all = {0, 0, static_cast<float>(m_width), static_cast<float>(m_height)};
						c.draw_bitmap(*m_frame, all, 1, interpolation::nearest, &all);

						draw_overlay(c);

						const bool drawn = c.end_draw();
						c.set_target(nullptr);
						if(!drawn)
						{
							release();
							return false;
						}

						const present_result presented = m_swap->present(0);
						if(presented == present_result::lost)
						{
							lost();
							return false;
						}

						return presented == present_result::ok;
					}
				} // namespace

				std::unique_ptr<window_surface> new_window_surface(HWND__* hwnd, dg::api api)
				{
					return std::make_unique<gpu_window_surface>(hwnd, api);
				}
			} // namespace gpu_backend
		} // namespace draw
	} // namespace display
} // namespace yurba
