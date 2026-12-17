#pragma once

#include <windows.h>
#include <cstdint>
#include <string>
#include <vector>

namespace yurba
{
	namespace display
	{
		struct monitor_info
		{
				HMONITOR handle = nullptr;
				// As Windows Settings shows it, e.g. "DELL U2720Q"; empty for some built-in screens.
				std::wstring name;
				// The GDI device name, e.g. \\.\DISPLAY1.
				std::wstring device;
				// Screen pixels; work leaves out the taskbar.
				RECT bounds{};
				RECT work{};
				// DPI / 96
				float scale = 1;
				bool primary = false;
				// Hz, e.g. 59.94 or 143.98.
				double refresh_rate = 60;
				int bits_per_color = 8;
				bool hdr_supported = false;
				// HDR is on in Windows: hdr10 and scrgb swap chains show real HDR.
				bool hdr_on = false;
				// Nits that SDR white (1.0 in scRGB) is shown at while HDR is on.
				float sdr_white = 80;
				// Nits, as the monitor reports them; 0 if it doesn't. max is the peak in a small area.
				float max_luminance = 0;
				float max_full_frame_luminance = 0;
				float min_luminance = 0;
				// The GPU DXGI lists the monitor under; see display_adapter_luid() for the one that drives it.
				uint64_t adapter_luid = 0;
		};

		// Every monitor of the desktop, the primary first.
		std::vector<monitor_info> monitors();
		// Null: the primary monitor.
		monitor_info monitor_of(HMONITOR m);
		monitor_info monitor_of(HWND window);
	} // namespace display
} // namespace yurba
