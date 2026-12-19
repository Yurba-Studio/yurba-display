#include <yurba/display/d3d12.h>
#include "../common/adapter.h"
#include <d3d12sdklayers.h>
#include <dcomp.h>
#include <mutex>

namespace yurba
{
	namespace display
	{
		namespace d3d12
		{
			using detail::ComPtr;

			// d3d12.h declares these without defining them, and dxguid.lib of older SDKs lacks them
			constexpr GUID clsid_device_factory = {0x114863bf, 0xc386, 0x4aee, {0xb3, 0x9d, 0x8f, 0x0b, 0xbb, 0x06, 0x29, 0x55}};
			constexpr GUID clsid_debug = {0xf2352aeb, 0xdd84, 0x49fe, {0xb9, 0x7b, 0xa9, 0xdc, 0xfd, 0xcc, 0x1b, 0x4f}};

			struct device::impl
			{
					ComPtr<ID3D12Device> d3d;
					ComPtr<ID3D12CommandQueue> queue;
					ComPtr<IDXGIFactory4> factory;
					ComPtr<IDCompositionDevice> composition;
					bool composition_tried = false;
					ComPtr<ID3D12Fence> fence;
					std::mutex signal_lock;
					uint64_t next = 0;
					uint64_t luid = 0;
					bool warp = false;

					~impl()
					{
						// nothing of ours may still be on the queue when the device goes
						if(fence && queue)
						{
							const uint64_t v = ++next;
							if(SUCCEEDED(queue->Signal(fence.Get(), v))) reach(v, 5000);
						}
					}

					bool reach(uint64_t value, DWORD timeout_ms) const
					{
						if(fence->GetCompletedValue() >= value) return true;
						if(timeout_ms == INFINITE) return SUCCEEDED(fence->SetEventOnCompletion(value, nullptr));

						HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
						if(!event) return false;

						const bool reached =
							SUCCEEDED(fence->SetEventOnCompletion(value, event)) && WaitForSingleObject(event, timeout_ms) == WAIT_OBJECT_0;
						CloseHandle(event);
						return reached;
					}
			};

			namespace
			{
				// The debug layer goes through a device factory of its own where possible: if the installed layer doesn't fit
				// this Direct3D, the device is then made without it. The older global switch can't be undone.
				ComPtr<ID3D12DeviceFactory> enable_debug_layer()
				{
					ComPtr<ID3D12DeviceFactory> factory;
					ComPtr<ID3D12Debug> layer;

					if(SUCCEEDED(D3D12GetInterface(clsid_device_factory, IID_PPV_ARGS(&factory))))
					{
						if(FAILED(factory->GetConfigurationInterface(clsid_debug, IID_PPV_ARGS(&layer)))) return nullptr;

						layer->EnableDebugLayer();
						return factory;
					}

					if(SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&layer)))) layer->EnableDebugLayer();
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
				auto& m = *d->m;

				const bool debug = detail::debug_layer_wanted();

				if(FAILED(CreateDXGIFactory2(debug ? DXGI_CREATE_FACTORY_DEBUG : 0, IID_PPV_ARGS(&m.factory))) &&
				   FAILED(CreateDXGIFactory2(0, IID_PPV_ARGS(&m.factory))))
					return nullptr;

				ComPtr<ID3D12DeviceFactory> debug_factory = debug ? enable_debug_layer() : nullptr;

				auto make = [&](IUnknown* adapter)
				{
					if(debug_factory && SUCCEEDED(debug_factory->CreateDevice(adapter, o.min_level, IID_PPV_ARGS(&m.d3d)))) return true;

					return SUCCEEDED(D3D12CreateDevice(adapter, o.min_level, IID_PPV_ARGS(&m.d3d)));
				};

				bool ok = false;
				if(!o.force_warp)
				{
					const detail::adapter_choice c = detail::pick_adapters(o.adapter_luid, o.choice);

					if(c.named) ok = make(c.named.Get());
					if(!ok && c.chosen) ok = make(c.chosen.Get());

					ComPtr<IDXGIAdapter1> a;
					for(UINT i = 0; !ok && m.factory->EnumAdapters1(i, &a) != DXGI_ERROR_NOT_FOUND; i++, a.Reset())
					{
						DXGI_ADAPTER_DESC1 desc{};
						if(SUCCEEDED(a->GetDesc1(&desc)) && !(desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) ok = make(a.Get());
					}
				}

				if(!ok && (o.allow_warp || o.force_warp))
				{
					ComPtr<IDXGIAdapter> warp;
					if(SUCCEEDED(m.factory->EnumWarpAdapter(IID_PPV_ARGS(&warp)))) ok = make(warp.Get());

					m.warp = ok;
				}

				if(!ok) return nullptr;

				m.luid = detail::luid_of(m.d3d->GetAdapterLuid());

				D3D12_COMMAND_QUEUE_DESC q{};
				q.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;

				if(FAILED(m.d3d->CreateCommandQueue(&q, IID_PPV_ARGS(&m.queue)))) return nullptr;

				if(FAILED(m.d3d->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&m.fence)))) return nullptr;

				return d;
			}

			ID3D12Device* device::d3d() const
			{
				return m->d3d.Get();
			}

			ID3D12CommandQueue* device::queue() const
			{
				return m->queue.Get();
			}

			IDXGIFactory4* device::factory() const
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

			ID3D12Fence* device::fence() const
			{
				return m->fence.Get();
			}

			uint64_t device::completed() const
			{
				return m->fence->GetCompletedValue();
			}

			IDCompositionDevice* device::composition()
			{
				if(!m->composition && !m->composition_tried)
				{
					m->composition_tried = true;
					// only shows the swap chain, so it needs no rendering device
					DCompositionCreateDevice(nullptr, IID_PPV_ARGS(&m->composition));
				}

				return m->composition.Get();
			}

			uint64_t device::signal()
			{
				std::lock_guard<std::mutex> guard(m->signal_lock);
				const uint64_t v = ++m->next;
				m->queue->Signal(m->fence.Get(), v);
				return v;
			}

			bool device::wait(uint64_t value, DWORD timeout_ms)
			{
				// a removed device's fence reads UINT64_MAX, so the first check returns
				if(m->fence->GetCompletedValue() >= value) return true;
				if(removed()) return false;
				return m->reach(value, timeout_ms);
			}

			void device::idle()
			{
				wait(signal());
			}
		} // namespace d3d12
	} // namespace display
} // namespace yurba
