#pragma once

#include <yurba/display/draw.h>
#include <yurba/display/gpu/device.h>

#include <memory>

namespace yurba
{
	namespace display
	{
		namespace draw
		{
			// Draws with display::gpu: on the shared Direct3D 11 device, or on a Direct3D 12 or Vulkan device of the same GPU.
			namespace gpu_backend
			{
				// Direct3D 11's where the API can't run on the GPU
				device& backend_device(display::gpu::api api = display::gpu::api::d3d11);

				// the device that draws on a program's device in this generation; null: none does
				device* hosted_device(uint64_t generation);
				bool use_device(display::gpu::device* host);

				// api, or Direct3D 11 where it can't run on the GPU
				display::gpu::api api_in_use(display::gpu::api api);

				std::unique_ptr<window_surface> new_window_surface(HWND__* hwnd, display::gpu::api api);
			} // namespace gpu_backend
		} // namespace draw
	} // namespace display
} // namespace yurba
