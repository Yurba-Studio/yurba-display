// What the Direct3D 11, Direct3D 12 and Vulkan parts share: which GPU to draw on, what the pixels of a swap chain
// mean, and how a present went.
#pragma once

#include <windows.h>
#include <cstdint>

namespace yurba
{
namespace display
{
	// The GPU a device is made on when no LUID is given.
	enum class gpu
	{
		display,          // the one driving the main monitor
		low_power,        // usually the integrated one
		high_performance, // usually the discrete one: games
		system_default,   // whatever DXGI lists first
	};

	// What a swap chain's pixels hold.
	enum class color_mode
	{
		sdr,   // 8 bits per channel, sRGB
		sdr10, // 10 bits per channel, sRGB: less banding in gradients
		hdr10, // 10 bits per channel, BT.2020 colours with the PQ curve
		scrgb, // 16-bit float, linear BT.709; 1.0 is SDR white and more is brighter
		// hdr10 and scrgb are real HDR on a monitor with HDR on (monitor_info::hdr_on); elsewhere Windows maps them to SDR.
	};

	// Brightness of HDR content, for the monitor's tone mapping. Nits.
	struct hdr_metadata
	{
		float max_luminance = 1000;
		float min_luminance = 0.001f;
		// the brightest pixel of the content
		float max_content_light = 1000;
		// the brightest frame on average
		float max_frame_average = 400;
	};

	enum class present_result
	{
		ok,
		lost, // the device is gone: make a new device and new surfaces
		failed,
	};

	// The LUID of the GPU that drives a monitor (null: the main one), or 0. On a hybrid laptop this is the integrated
	// GPU for the built-in screen, although DXGI lists that screen under the discrete one.
	uint64_t display_adapter_luid(HMONITOR monitor = nullptr);

	// Window swap chains may tear when presented without vsync. That is also what lets a G-SYNC or FreeSync monitor
	// follow the frame rate in a window or borderless full screen.
	bool tearing_supported();
}
}
