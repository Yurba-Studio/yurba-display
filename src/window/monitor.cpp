#include <yurba/display/monitor.h>
#include "../common/adapter.h"
#include <shellscalingapi.h>
#include <algorithm>

namespace yurba
{
	namespace display
	{
		namespace
		{
			// DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO_2 of Windows 11 24H2; the SDK shows it only for a newer NTDDI_VERSION.
			struct color_info_2
			{
					DISPLAYCONFIG_DEVICE_INFO_HEADER header;

					union
					{
							struct
							{
									UINT32 supported : 1, active : 1, reserved1 : 1, limited : 1, hdr_supported : 1, hdr_user_enabled : 1,
										wide_supported : 1, wide_user_enabled : 1, reserved : 24;
							};

							UINT32 value;
					};

					DISPLAYCONFIG_COLOR_ENCODING encoding;
					UINT32 bits_per_color;
					UINT32 mode; // 0 SDR, 1 WCG, 2 HDR
			};

			const auto get_color_info_2 = DISPLAYCONFIG_DEVICE_INFO_TYPE(15);

			template<class T>
			bool device_info(T& info, DISPLAYCONFIG_DEVICE_INFO_TYPE type, LUID adapter, UINT32 id)
			{
				info.header = {type, sizeof(T), adapter, id};
				return DisplayConfigGetDeviceInfo(&info.header) == ERROR_SUCCESS;
			}

			// DisplayConfig has the exact refresh rate, the name and the HDR state; paths are matched by GDI device name.
			void add_display_config(std::vector<monitor_info>& list)
			{
				UINT32 np = 0;
				UINT32 nm = 0;
				if(GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &np, &nm) != ERROR_SUCCESS) return;

				std::vector<DISPLAYCONFIG_PATH_INFO> paths(np);
				std::vector<DISPLAYCONFIG_MODE_INFO> modes(nm);
				if(QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &np, paths.data(), &nm, modes.data(), nullptr) != ERROR_SUCCESS) return;

				for(UINT32 i = 0; i < np; i++)
				{
					const DISPLAYCONFIG_PATH_INFO& p = paths[i];

					DISPLAYCONFIG_SOURCE_DEVICE_NAME source{};
					if(!device_info(source, DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME, p.sourceInfo.adapterId, p.sourceInfo.id)) continue;

					auto it =
						std::find_if(list.begin(), list.end(), [&](const monitor_info& m) { return m.device == source.viewGdiDeviceName; });
					if(it == list.end()) continue;

					const LUID a = p.targetInfo.adapterId;
					const UINT32 id = p.targetInfo.id;

					const DISPLAYCONFIG_RATIONAL& rate = p.targetInfo.refreshRate;
					if(rate.Denominator) it->refresh_rate = double(rate.Numerator) / rate.Denominator;

					DISPLAYCONFIG_TARGET_DEVICE_NAME target{};
					if(device_info(target, DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME, a, id)) it->name = target.monitorFriendlyDeviceName;

					color_info_2 c2{};
					DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO c{};
					if(device_info(c2, get_color_info_2, a, id))
					{
						it->hdr_supported = c2.hdr_supported;
						it->hdr_on = c2.mode == 2;
						it->bits_per_color = int(c2.bits_per_color);
					}
					else if(device_info(c, DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO, a, id))
					{
						it->hdr_supported = c.advancedColorSupported;
						it->hdr_on = c.advancedColorEnabled && !c.wideColorEnforced;
						it->bits_per_color = int(c.bitsPerColorChannel);
					}

					DISPLAYCONFIG_SDR_WHITE_LEVEL white{};
					if(it->hdr_on && device_info(white, DISPLAYCONFIG_DEVICE_INFO_GET_SDR_WHITE_LEVEL, a, id))
						it->sdr_white = white.SDRWhiteLevel / 1000.0f * 80; // in units of 80 nits / 1000
				}
			}

			// DXGI has the luminance the monitor reports.
			void add_dxgi(std::vector<monitor_info>& list)
			{
				detail::ComPtr<IDXGIFactory1> f;
				if(FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&f)))) return;

				detail::ComPtr<IDXGIAdapter1> adapter;
				for(UINT i = 0; f->EnumAdapters1(i, &adapter) != DXGI_ERROR_NOT_FOUND; i++)
				{
					DXGI_ADAPTER_DESC1 ad;
					adapter->GetDesc1(&ad);

					detail::ComPtr<IDXGIOutput> out;
					for(UINT j = 0; adapter->EnumOutputs(j, &out) != DXGI_ERROR_NOT_FOUND; j++)
					{
						detail::ComPtr<IDXGIOutput6> o6;
						DXGI_OUTPUT_DESC1 d;
						if(FAILED(out.As(&o6)) || FAILED(o6->GetDesc1(&d))) continue;

						auto it = std::find_if(list.begin(), list.end(), [&](const monitor_info& m) { return m.handle == d.Monitor; });
						if(it == list.end() || it->adapter_luid) continue;

						it->adapter_luid = detail::luid_of(ad.AdapterLuid);
						it->max_luminance = d.MaxLuminance;
						it->max_full_frame_luminance = d.MaxFullFrameLuminance;
						it->min_luminance = d.MinLuminance;
					}
				}
			}

			monitor_info basic(HMONITOR h)
			{
				monitor_info m;
				m.handle = h;

				MONITORINFOEXW mi{};
				mi.cbSize = sizeof(mi);
				if(GetMonitorInfoW(h, &mi))
				{
					m.device = mi.szDevice;
					m.bounds = mi.rcMonitor;
					m.work = mi.rcWork;
					m.primary = mi.dwFlags & MONITORINFOF_PRIMARY;

					// whole hertz, for where DisplayConfig is refused (a low-integrity process)
					DEVMODEW dm{};
					dm.dmSize = sizeof(dm);
					if(EnumDisplaySettingsW(mi.szDevice, ENUM_CURRENT_SETTINGS, &dm) && dm.dmDisplayFrequency > 1)
						m.refresh_rate = dm.dmDisplayFrequency;
				}

				UINT dx = 96;
				UINT dy = 96;
				GetDpiForMonitor(h, MDT_EFFECTIVE_DPI, &dx, &dy);
				m.scale = dx / 96.0f;

				return m;
			}

			std::vector<monitor_info> details(std::vector<monitor_info> list)
			{
				add_display_config(list);
				add_dxgi(list);
				return list;
			}
		} // namespace

		std::vector<monitor_info> monitors()
		{
			std::vector<monitor_info> list;
			EnumDisplayMonitors(
				nullptr, nullptr,
				[](HMONITOR h, HDC, LPRECT, LPARAM p)
				{
					((std::vector<monitor_info>*) p)->push_back(basic(h));
					return TRUE;
				},
				(LPARAM) &list);

			std::stable_partition(list.begin(), list.end(), [](const monitor_info& m) { return m.primary; });

			return details(std::move(list));
		}

		monitor_info monitor_of(HMONITOR m)
		{
			if(!m) m = MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY);
			return details({basic(m)}).front();
		}

		monitor_info monitor_of(HWND window)
		{
			return monitor_of(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST));
		}
	} // namespace display
} // namespace yurba
