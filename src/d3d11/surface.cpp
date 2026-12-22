#include <yurba/display/d3d11.h>
#include "../common/swap_chain.h"
#include <algorithm>

namespace yurba
{
	namespace display
	{
		namespace d3d11
		{
			using detail::ComPtr;

			struct surface::impl
			{
					std::shared_ptr<device> dev;
					detail::swap_chain chain;
					ComPtr<ID3D11Texture2D> back;
					int width = 1;
					int height = 1;
					UINT flags = 0;
					bool tearing = false;
					HANDLE wait = nullptr;
					color_mode color = color_mode::sdr;

					bool resize_to(color_mode c)
					{
						device::lock l(*dev);
						return SUCCEEDED(swap()->ResizeBuffers(0, UINT(width), UINT(height), detail::format_of(c), flags));
					}

					~impl()
					{
						if(wait) CloseHandle(wait);
					}

					IDXGISwapChain1* swap() const { return chain.swap.Get(); }

					UINT present_flags(UINT sync_interval) const { return sync_interval == 0 && tearing ? DXGI_PRESENT_ALLOW_TEARING : 0; }

					present_result result_of(HRESULT hr) const { return detail::present_result_of(hr, FAILED(hr) && dev->removed()); }
			};

			surface::surface() : m(new impl)
			{
			}

			surface::~surface() = default;

			std::unique_ptr<surface> surface::create(std::shared_ptr<device> dev, HWND hwnd, int width, int height,
			                                         const surface_options& o)
			{
				if(!dev || (!hwnd && !o.composition_surface)) return nullptr;

				std::unique_ptr<surface> s(new surface);
				auto& m = *s->m;
				m.dev = std::move(dev);
				m.width = std::max(1, width);
				m.height = std::max(1, height);

				detail::swap_chain_request r;
				r.factory = m.dev->factory();
				r.device = m.dev->d3d();
				r.hwnd = hwnd;
				r.handle = o.composition_surface;
				r.no_scaling = o.no_scaling;
				r.target = o.composition_surface ? detail::swap_target::handle
				           : o.composition       ? detail::swap_target::composition
				                                 : detail::swap_target::window;

				if(r.target == detail::swap_target::composition) r.composition = m.dev->composition();

				m.tearing = r.target == detail::swap_target::window && o.allow_tearing && detail::tearing_supported(r.factory);

				if(o.waitable_latency) m.flags |= DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
				if(m.tearing) m.flags |= DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING;

				DXGI_SWAP_CHAIN_DESC1 d{};
				d.Width = UINT(m.width);
				d.Height = UINT(m.height);
				d.Format = detail::format_of(o.color);
				d.SampleDesc.Count = 1;
				d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
				d.BufferCount = std::max(2u, o.buffers);
				d.SwapEffect = o.discard ? DXGI_SWAP_EFFECT_FLIP_DISCARD : DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
				d.Flags = m.flags;

				if(!detail::make_swap_chain(r, d, o.transparent, m.chain)) return nullptr;
				if(o.color != color_mode::sdr && !detail::apply_color(m.swap(), o.color)) return nullptr;

				m.color = o.color;

				if(o.waitable_latency)
				{
					ComPtr<IDXGISwapChain2> s2;
					if(FAILED(m.chain.swap.As(&s2))) return nullptr;

					s2->SetMaximumFrameLatency(o.waitable_latency);
					m.wait = s2->GetFrameLatencyWaitableObject();
				}

				return s;
			}

			bool surface::resize(int width, int height)
			{
				width = std::max(1, width);
				height = std::max(1, height);

				if(width == m->width && height == m->height) return true;

				m->back.Reset();

				HRESULT hr;
				{
					device::lock l(*m->dev);
					hr = m->swap()->ResizeBuffers(0, UINT(width), UINT(height), DXGI_FORMAT_UNKNOWN, m->flags);
				}

				if(FAILED(hr)) return false;

				m->width = width;
				m->height = height;
				return true;
			}

			int surface::width() const
			{
				return m->width;
			}

			int surface::height() const
			{
				return m->height;
			}

			const std::shared_ptr<device>& surface::owner() const
			{
				return m->dev;
			}

			IDXGISwapChain1* surface::swap_chain() const
			{
				return m->swap();
			}

			bool surface::stretched() const
			{
				return m->chain.stretched;
			}

			bool surface::tearing() const
			{
				return m->tearing;
			}

			HANDLE surface::frame_wait() const
			{
				return m->wait;
			}

			color_mode surface::color() const
			{
				return m->color;
			}

			DXGI_FORMAT surface::format() const
			{
				return detail::format_of(m->color);
			}

			bool surface::set_hdr_metadata(const hdr_metadata& md)
			{
				return detail::apply_metadata(m->swap(), md);
			}

			bool surface::set_color(color_mode c)
			{
				if(c == m->color) return true;

				m->back.Reset();
				if(!m->resize_to(c)) return false;

				if(detail::apply_color(m->swap(), c))
				{
					m->color = c;
					return true;
				}

				m->resize_to(m->color);
				detail::apply_color(m->swap(), m->color);
				return false;
			}

			ID3D11Texture2D* surface::back_buffer()
			{
				if(!m->back) m->swap()->GetBuffer(0, IID_PPV_ARGS(&m->back));
				return m->back.Get();
			}

			present_result surface::present(UINT sync_interval)
			{
				HRESULT hr;
				{
					device::lock l(*m->dev);
					hr = m->swap()->Present(sync_interval, m->present_flags(sync_interval));
				}

				// buffer 0 of a flip swap chain is a different texture after each present
				m->back.Reset();

				return m->result_of(hr);
			}

			present_result surface::present_copy(ID3D11Texture2D* source, UINT sync_interval)
			{
				ID3D11Texture2D* back = back_buffer();
				if(!back || !source) return m->dev->removed() ? present_result::lost : present_result::failed;

				HRESULT hr;
				{
					device::lock l(*m->dev);
					m->dev->context()->CopyResource(back, source);
					hr = m->swap()->Present(sync_interval, m->present_flags(sync_interval));
				}

				m->back.Reset();

				return m->result_of(hr);
			}

			void fit_swap_size(HWND hwnd, UINT need_width, UINT need_height, UINT& width, UINT& height)
			{
				MONITORINFO mi = {sizeof mi};
				if(!GetMonitorInfo(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &mi)) return;

				const UINT mw = (UINT) std::max(0L, mi.rcMonitor.right - mi.rcMonitor.left);
				const UINT mh = (UINT) std::max(0L, mi.rcMonitor.bottom - mi.rcMonitor.top);

				width = std::max(need_width, std::min(width, mw));
				height = std::max(need_height, std::min(height, mh));
			}
		} // namespace d3d11
	} // namespace display
} // namespace yurba
