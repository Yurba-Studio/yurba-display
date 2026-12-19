#pragma once

#include <yurba/display/gpu.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

namespace yurba
{
	namespace display
	{
		namespace detail
		{
			using Microsoft::WRL::ComPtr;

			inline uint64_t luid_of(const LUID& l)
			{
				return (uint64_t(uint32_t(l.HighPart)) << 32) | l.LowPart;
			}

			// The hardware adapter with this LUID, or null.
			ComPtr<IDXGIAdapter1> adapter_of(uint64_t luid);

			// Adapters to try, best first. Both can be null; then the caller falls back to its API's default.
			struct adapter_choice
			{
					ComPtr<IDXGIAdapter1> named;  // the LUID the program asked for
					ComPtr<IDXGIAdapter1> chosen; // what the gpu choice points to
			};

			adapter_choice pick_adapters(uint64_t luid, gpu_preference choice);

			// YURBA_D3D_DEBUG=1
			bool debug_layer_wanted();
			bool env_on(const char* name);
		} // namespace detail
	} // namespace display
} // namespace yurba
