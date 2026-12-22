#include <yurba/display/d3d12.h>
#include "../common/swap_chain.h"
#include <algorithm>
#include <vector>

namespace yurba
{
	namespace display
	{
		namespace d3d12
		{
			using detail::ComPtr;

			struct surface::impl
			{
					std::shared_ptr<device> dev;
					detail::swap_chain chain;
					ComPtr<IDXGISwapChain3> swap;
					ComPtr<ID3D12DescriptorHeap> rtv_heap;
					UINT rtv_size = 0;
					std::vector<ComPtr<ID3D12Resource>> buffers;
					int width = 1;
					int height = 1;
					UINT count = 3;
					UINT flags = 0;
					bool tearing = false;
					HANDLE wait = nullptr;
					color_mode color = color_mode::sdr;

					~impl()
					{
						if(dev) dev->idle();
						if(wait) CloseHandle(wait);
					}

					bool take_buffers()
					{
						buffers.assign(count, nullptr);

						D3D12_CPU_DESCRIPTOR_HANDLE h = rtv_heap->GetCPUDescriptorHandleForHeapStart();
						for(UINT i = 0; i < count; i++, h.ptr += rtv_size)
						{
							if(FAILED(swap->GetBuffer(i, IID_PPV_ARGS(&buffers[i])))) return false;
							dev->d3d()->CreateRenderTargetView(buffers[i].Get(), nullptr, h);
						}

						return true;
					}

					// ResizeBuffers needs every reference to the buffers gone and the GPU done with them.
					bool remake(int w, int h, color_mode c)
					{
						dev->idle();
						buffers.clear();

						const HRESULT hr = swap->ResizeBuffers(count, UINT(w), UINT(h), detail::format_of(c), flags);
						if(FAILED(hr)) return false;

						width = w;
						height = h;

						return take_buffers();
					}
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
				m.count = std::clamp(o.buffers, 2u, UINT(DXGI_MAX_SWAP_CHAIN_BUFFERS));

				detail::swap_chain_request r;
				r.factory = m.dev->factory();
				r.device = m.dev->queue();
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
				d.BufferCount = m.count;
				d.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
				d.Flags = m.flags;

				if(!detail::make_swap_chain(r, d, o.transparent, m.chain)) return nullptr;
				if(FAILED(m.chain.swap.As(&m.swap))) return nullptr;
				if(o.color != color_mode::sdr && !detail::apply_color(m.swap.Get(), o.color)) return nullptr;

				m.color = o.color;

				if(o.waitable_latency)
				{
					m.swap->SetMaximumFrameLatency(o.waitable_latency);
					m.wait = m.swap->GetFrameLatencyWaitableObject();
				}

				D3D12_DESCRIPTOR_HEAP_DESC hd{};
				hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
				hd.NumDescriptors = m.count;
				if(FAILED(m.dev->d3d()->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&m.rtv_heap)))) return nullptr;

				m.rtv_size = m.dev->d3d()->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
				if(!m.take_buffers()) return nullptr;

				return s;
			}

			bool surface::resize(int width, int height)
			{
				width = std::max(1, width);
				height = std::max(1, height);

				if(width == m->width && height == m->height) return true;
				return m->remake(width, height, m->color);
			}

			bool surface::set_color(color_mode c)
			{
				if(c == m->color) return true;
				if(!m->remake(m->width, m->height, c)) return false;

				if(detail::apply_color(m->swap.Get(), c))
				{
					m->color = c;
					return true;
				}

				m->remake(m->width, m->height, m->color);
				detail::apply_color(m->swap.Get(), m->color);

				return false;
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
				return detail::apply_metadata(m->swap.Get(), md);
			}

			int surface::width() const
			{
				return m->width;
			}

			int surface::height() const
			{
				return m->height;
			}

			UINT surface::buffer_count() const
			{
				return m->count;
			}

			UINT surface::index() const
			{
				return m->swap->GetCurrentBackBufferIndex();
			}

			ID3D12Resource* surface::buffer(UINT i) const
			{
				return i < m->buffers.size() ? m->buffers[i].Get() : nullptr;
			}

			ID3D12Resource* surface::back_buffer() const
			{
				return buffer(index());
			}

			const std::shared_ptr<device>& surface::owner() const
			{
				return m->dev;
			}

			IDXGISwapChain3* surface::swap_chain() const
			{
				return m->swap.Get();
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

			D3D12_CPU_DESCRIPTOR_HANDLE surface::rtv() const
			{
				D3D12_CPU_DESCRIPTOR_HANDLE h = m->rtv_heap->GetCPUDescriptorHandleForHeapStart();
				h.ptr += SIZE_T(index()) * m->rtv_size;
				return h;
			}

			present_result surface::present(UINT sync_interval)
			{
				const UINT flags = sync_interval == 0 && m->tearing ? DXGI_PRESENT_ALLOW_TEARING : 0;

				const HRESULT hr = m->swap->Present(sync_interval, flags);
				return detail::present_result_of(hr, FAILED(hr) && m->dev->removed());
			}
		} // namespace d3d12
	} // namespace display
} // namespace yurba
