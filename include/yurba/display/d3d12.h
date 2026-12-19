#pragma once

#include "gpu.h"
#include <d3d12.h>
#include <dxgi1_4.h>
#include <memory>

struct IDCompositionDevice;

namespace yurba
{
	namespace display
	{
		namespace d3d12
		{
			class device
			{
				public:
					struct options
					{
							// Tried first: (HighPart << 32) | LowPart, or 0.
							uint64_t adapter_luid = 0;
							display::gpu_preference choice = display::gpu_preference::display;
							bool allow_warp = true;
							bool force_warp = false;
							D3D_FEATURE_LEVEL min_level = D3D_FEATURE_LEVEL_11_0;
					};

					// Null if no device could be made. YURBA_D3D_DEBUG=1 turns on the debug layer where it's installed.
					static std::shared_ptr<device> create(const options& o);

					static std::shared_ptr<device> create() { return create(options()); }

					~device();
					device(const device&) = delete;
					device& operator=(const device&) = delete;

					ID3D12Device* d3d() const;
					// The direct queue surfaces present on.
					ID3D12CommandQueue* queue() const;
					IDXGIFactory4* factory() const;
					IDCompositionDevice* composition();
					uint64_t adapter_luid() const;
					bool warp() const;
					bool removed() const;

					// A fence on the queue. signal() queues the next value and returns it; wait() blocks until the GPU reaches a
					// value (false on timeout or a lost device); idle() waits for everything queued so far. Any thread.
					ID3D12Fence* fence() const;
					uint64_t signal();
					uint64_t completed() const;
					bool wait(uint64_t value, DWORD timeout_ms = INFINITE);
					void idle();

					struct impl;

				private:
					device();
					std::unique_ptr<impl> m;
			};

			struct surface_options
			{
					// Premultiplied alpha; composition swap chains only.
					bool transparent = false;
					bool composition = true;
					UINT buffers = 3;
					bool no_scaling = false;
					UINT waitable_latency = 0;
					bool allow_tearing = true;
					HANDLE composition_surface = nullptr;
					// create() fails if the swap chain can't show it.
					color_mode color = color_mode::sdr;
			};

			// A B8G8R8A8 flip-discard swap chain with a render target view per buffer. Barriers are the caller's job: a buffer
			// must be in D3D12_RESOURCE_STATE_PRESENT when present() is called.
			class surface
			{
				public:
					static std::unique_ptr<surface> create(std::shared_ptr<device> dev, HWND hwnd, int width, int height,
					                                       const surface_options& o = surface_options());
					~surface();
					surface(const surface&) = delete;
					surface& operator=(const surface&) = delete;

					// Waits for the GPU to finish with the buffers first.
					bool resize(int width, int height);
					int width() const;
					int height() const;
					UINT buffer_count() const;
					// The buffer to draw into now; changes after each present().
					UINT index() const;
					ID3D12Resource* back_buffer() const;
					ID3D12Resource* buffer(UINT i) const;
					D3D12_CPU_DESCRIPTOR_HANDLE rtv() const;
					present_result present(UINT sync_interval = 1);
					const std::shared_ptr<device>& owner() const;
					IDXGISwapChain3* swap_chain() const;
					bool stretched() const;
					bool tearing() const;
					HANDLE frame_wait() const;
					// Waits for the GPU and remakes the buffers in the new format; false keeps the old mode.
					bool set_color(color_mode c);
					color_mode color() const;
					DXGI_FORMAT format() const;
					// For hdr10 and scrgb.
					bool set_hdr_metadata(const hdr_metadata& m);

					struct impl;

				private:
					surface();
					std::unique_ptr<impl> m;
			};
		} // namespace d3d12
	} // namespace display
} // namespace yurba
