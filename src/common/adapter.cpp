#include "adapter.h"

namespace yurba
{
	namespace display
	{
		namespace
		{
			// The adapter the display driver scans this monitor out from. Not exported by name, hence GetProcAddress.
			uint64_t scanout_luid(HMONITOR monitor)
			{
				struct open_from_gdi
				{
						WCHAR DeviceName[32];
						UINT hAdapter;
						LUID AdapterLuid;
						UINT VidPnSourceId;
				};

				struct close_adapter
				{
						UINT hAdapter;
				};

				using open_fn = LONG(APIENTRY*)(open_from_gdi*);
				using close_fn = LONG(APIENTRY*)(const close_adapter*);

				HMODULE gdi = GetModuleHandleW(L"gdi32.dll");
				auto open = gdi ? (open_fn) GetProcAddress(gdi, "D3DKMTOpenAdapterFromGdiDisplayName") : nullptr;
				auto close = gdi ? (close_fn) GetProcAddress(gdi, "D3DKMTCloseAdapter") : nullptr;

				MONITORINFOEXW mi{};
				mi.cbSize = sizeof(mi);
				if(!open || !GetMonitorInfoW(monitor, &mi)) return 0;

				open_from_gdi a{};
				wcsncpy_s(a.DeviceName, mi.szDevice, _TRUNCATE);

				if(open(&a) != 0) return 0;

				if(close)
				{
					close_adapter c = {a.hAdapter};
					close(&c);
				}

				const uint64_t luid = detail::luid_of(a.AdapterLuid);
				return detail::adapter_of(luid) ? luid : 0;
			}

			// The adapter DXGI lists the monitor's output under, else the first one with any output.
			uint64_t output_luid(HMONITOR monitor)
			{
				using detail::ComPtr;
				ComPtr<IDXGIFactory1> factory;
				if(FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return 0;

				uint64_t first = 0;
				ComPtr<IDXGIAdapter1> adapter;
				for(UINT i = 0; factory->EnumAdapters1(i, &adapter) != DXGI_ERROR_NOT_FOUND; i++, adapter.Reset())
				{
					DXGI_ADAPTER_DESC1 ad;
					if(FAILED(adapter->GetDesc1(&ad)) || (ad.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) continue;

					ComPtr<IDXGIOutput> output;
					for(UINT o = 0; adapter->EnumOutputs(o, &output) != DXGI_ERROR_NOT_FOUND; o++, output.Reset())
					{
						if(!first) first = detail::luid_of(ad.AdapterLuid);

						DXGI_OUTPUT_DESC od;
						if(SUCCEEDED(output->GetDesc(&od)) && od.Monitor == monitor) return detail::luid_of(ad.AdapterLuid);
					}
				}

				return first;
			}
		} // namespace

		uint64_t display_adapter_luid(HMONITOR monitor)
		{
			if(!monitor) monitor = MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
			if(uint64_t luid = scanout_luid(monitor)) return luid;
			return output_luid(monitor);
		}

		namespace detail
		{
			ComPtr<IDXGIAdapter1> adapter_of(uint64_t luid)
			{
				ComPtr<IDXGIFactory4> f;
				ComPtr<IDXGIAdapter1> a;
				LUID id = {DWORD(luid), LONG(luid >> 32)};
				if(!luid || FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&f))) || FAILED(f->EnumAdapterByLuid(id, IID_PPV_ARGS(&a))))
					return nullptr;

				DXGI_ADAPTER_DESC1 d{};
				if(FAILED(a->GetDesc1(&d)) || (d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) return nullptr;

				return a;
			}

			adapter_choice pick_adapters(uint64_t luid, gpu_preference choice)
			{
				adapter_choice c;
				c.named = adapter_of(luid);

				if(choice == gpu_preference::system_default) return c;

				// On a laptop's own screen the display GPU is the integrated one: the discrete GPU can stay asleep.
				if(choice == gpu_preference::display) c.chosen = adapter_of(display_adapter_luid());

				ComPtr<IDXGIFactory6> f6;
				if(!c.chosen && SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&f6))))
				{
					const auto pref = choice == gpu_preference::high_performance ? DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE
					                                                             : DXGI_GPU_PREFERENCE_MINIMUM_POWER;

					f6->EnumAdapterByGpuPreference(0, pref, IID_PPV_ARGS(&c.chosen));
				}

				DXGI_ADAPTER_DESC1 d{};
				if(c.chosen && (FAILED(c.chosen->GetDesc1(&d)) || (d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE))) c.chosen.Reset();

				return c;
			}

			bool env_on(const char* name)
			{
				char value[8];
				const DWORD n = GetEnvironmentVariableA(name, value, sizeof(value));
				return n > 0 && n < sizeof(value) && value[0] != '0';
			}

			bool debug_layer_wanted()
			{
				return env_on("YURBA_D3D_DEBUG");
			}
		} // namespace detail
	} // namespace display
} // namespace yurba
