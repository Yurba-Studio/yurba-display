#include <yurba/display/d3d11.h>
#include "../common/adapter.h"
#include <d3d10.h>
#include <dcomp.h>

namespace yurba
{
	namespace display
	{
		namespace d3d11
		{
			using detail::ComPtr;

			struct device::impl
			{
					ComPtr<ID3D11Device> d3d;
					ComPtr<ID3D11DeviceContext> context;
					ComPtr<IDXGIFactory2> factory;
					ComPtr<IDCompositionDevice> composition;
					bool composition_tried = false;
					uint64_t luid = 0;
					bool warp = false;
					std::function<void()> enter;
					std::function<void()> leave;

					// What create() and adopt() share once d3d is set.
					bool finish(UINT latency)
					{
						d3d->GetImmediateContext(&context);

						ComPtr<IDXGIDevice1> dxgi;
						ComPtr<IDXGIAdapter> adapter;
						if(FAILED(d3d.As(&dxgi)) || FAILED(dxgi->GetAdapter(&adapter)) ||
						   FAILED(adapter->GetParent(IID_PPV_ARGS(&factory))))
							return false;

						DXGI_ADAPTER_DESC desc{};
						if(SUCCEEDED(adapter->GetDesc(&desc))) luid = detail::luid_of(desc.AdapterLuid);

						if(latency) dxgi->SetMaximumFrameLatency(latency);

						return true;
					}
			};

			namespace
			{
				// Tries with video support (if asked), then without, then without the debug layer if it isn't installed.
				ComPtr<ID3D11Device> make_device(IDXGIAdapter* adapter, D3D_DRIVER_TYPE type, bool video)
				{
					static const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1,
					                                           D3D_FEATURE_LEVEL_10_0, D3D_FEATURE_LEVEL_9_3};

					// Direct2D needs BGRA support
					UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
					if(detail::debug_layer_wanted()) flags |= D3D11_CREATE_DEVICE_DEBUG;

					ComPtr<ID3D11Device> d;
					auto make = [&](UINT f)
					{
						return SUCCEEDED(D3D11CreateDevice(adapter, type, nullptr, f, levels, ARRAYSIZE(levels), D3D11_SDK_VERSION, &d,
						                                   nullptr, nullptr));
					};

					if(video && make(flags | D3D11_CREATE_DEVICE_VIDEO_SUPPORT)) return d;
					if(make(flags)) return d;
					if((flags & D3D11_CREATE_DEVICE_DEBUG) && make(flags & ~D3D11_CREATE_DEVICE_DEBUG)) return d;
					return nullptr;
				}
			} // namespace

			device::device() : m(new impl)
			{
			}

			device::~device() = default;

			std::shared_ptr<device> device::create(const options& o)
			{
				std::shared_ptr<device> d(new device);
				ComPtr<ID3D11Device>& d3d = d->m->d3d;

				if(!o.force_warp)
				{
					const detail::adapter_choice c = detail::pick_adapters(o.adapter_luid, o.choice);

					if(c.named) d3d = make_device(c.named.Get(), D3D_DRIVER_TYPE_UNKNOWN, o.video);
					if(!d3d && c.chosen) d3d = make_device(c.chosen.Get(), D3D_DRIVER_TYPE_UNKNOWN, o.video);
					if(!d3d) d3d = make_device(nullptr, D3D_DRIVER_TYPE_HARDWARE, o.video);
				}

				if(!d3d && (o.allow_warp || o.force_warp))
				{
					d3d = make_device(nullptr, D3D_DRIVER_TYPE_WARP, o.video);
					d->m->warp = d3d != nullptr;
				}

				if(!d3d) return nullptr;

				if(o.multithread_protected)
				{
					ComPtr<ID3D10Multithread> mt;
					if(SUCCEEDED(d3d.As(&mt))) mt->SetMultithreadProtected(TRUE);
				}

				if(!d->m->finish(o.max_frame_latency)) return nullptr;
				return d;
			}

			std::shared_ptr<device> device::adopt(ID3D11Device* d3d, std::function<void()> enter, std::function<void()> leave,
			                                      UINT max_frame_latency)
			{
				if(!d3d) return nullptr;

				std::shared_ptr<device> d(new device);
				d->m->d3d = d3d;
				d->m->enter = std::move(enter);
				d->m->leave = std::move(leave);

				if(!d->m->finish(max_frame_latency)) return nullptr;
				return d;
			}

			ID3D11Device* device::d3d() const
			{
				return m->d3d.Get();
			}

			ID3D11DeviceContext* device::context() const
			{
				return m->context.Get();
			}

			IDXGIFactory2* device::factory() const
			{
				return m->factory.Get();
			}

			uint64_t device::adapter_luid() const
			{
				return m->luid;
			}

			bool device::warp() const
			{
				return m->warp;
			}

			bool device::removed() const
			{
				return FAILED(m->d3d->GetDeviceRemovedReason());
			}

			IDCompositionDevice* device::composition()
			{
				if(!m->composition && !m->composition_tried)
				{
					m->composition_tried = true;

					ComPtr<IDXGIDevice> dxgi;
					if(SUCCEEDED(m->d3d.As(&dxgi))) DCompositionCreateDevice(dxgi.Get(), IID_PPV_ARGS(&m->composition));
				}

				return m->composition.Get();
			}

			void device::trim()
			{
				ComPtr<IDXGIDevice3> dxgi;
				if(FAILED(m->d3d.As(&dxgi))) return;

				lock l(*this);
				dxgi->Trim();
			}

			device::lock::lock(const device& d) : d(d)
			{
				if(d.m->enter) d.m->enter();
			}

			device::lock::~lock()
			{
				if(d.m->leave) d.m->leave();
			}
		} // namespace d3d11
	} // namespace display
} // namespace yurba
