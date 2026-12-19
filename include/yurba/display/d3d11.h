#pragma once

#include "gpu.h"
#include <d3d11.h>
#include <dxgi1_2.h>
#include <functional>
#include <memory>

struct IDCompositionDevice;

namespace yurba
{
	namespace display
	{
		namespace d3d11
		{
			class device
			{
				public:
					struct options
					{
							// Tried first: (HighPart << 32) | LowPart, or 0.
							uint64_t adapter_luid = 0;
							display::gpu_preference choice = display::gpu_preference::display;
							// Fall back to the software renderer when no GPU works.
							bool allow_warp = true;
							bool force_warp = false;
							// Needed by Media Foundation's video decoders.
							bool video = false;
							// The immediate context is used from several threads.
							bool multithread_protected = false;
							// Frames the CPU may queue ahead; 1 keeps input latency low, 0 leaves the DXGI default.
							UINT max_frame_latency = 1;
					};

					// Null if no device could be made. YURBA_D3D_DEBUG=1 turns on the debug layer where it's installed.
					static std::shared_ptr<device> create(const options& o);

					static std::shared_ptr<device> create() { return create(options()); }

					// Wraps a device made elsewhere. If its owner draws on other threads, enter and leave guard every use of the
					// immediate context here.
					static std::shared_ptr<device> adopt(ID3D11Device* d3d, std::function<void()> enter = {},
					                                     std::function<void()> leave = {}, UINT max_frame_latency = 1);
					~device();
					device(const device&) = delete;
					device& operator=(const device&) = delete;

					ID3D11Device* d3d() const;
					ID3D11DeviceContext* context() const;
					IDXGIFactory2* factory() const;
					// Null if DirectComposition isn't available.
					IDCompositionDevice* composition();
					uint64_t adapter_luid() const;
					bool warp() const;
					// The driver removed or reset the device: make a new one, and new surfaces.
					bool removed() const;
					// Hands unused memory back to the driver; call it when nothing is on screen.
					void trim();

					// Holds the immediate context for this scope (the enter/leave given to adopt()).
					class lock
					{
						public:
							explicit lock(const device& d);
							~lock();
							lock(const lock&) = delete;
							lock& operator=(const lock&) = delete;

						private:
							const device& d;
					};

					struct impl;

				private:
					device();
					std::unique_ptr<impl> m;
			};

			struct surface_options
			{
					// Premultiplied alpha, so the backdrop shows through. Pass window::transparent().
					bool transparent = false;
					// A DirectComposition swap chain; false gives a plain swap chain of the window.
					bool composition = true;
					UINT buffers = 2;
					// FLIP_DISCARD: every frame is drawn in full.
					bool discard = false;
					// Buffers bigger than the window aren't stretched, so they need resizing less often. Falls back to
					// stretching where the driver can't (surface::stretched()).
					bool no_scaling = false;
					// Frames for a latency waitable object (surface::frame_wait()); 0 for none.
					UINT waitable_latency = 0;
					// present(0) may tear, so frames aren't held to the monitor's refresh rate. Plain window swap chains only.
					bool allow_tearing = false;
					// Show the swap chain in this DirectComposition surface handle instead of a window.
					HANDLE composition_surface = nullptr;
					// create() fails if the swap chain can't show it.
					color_mode color = color_mode::sdr;
			};

			// A B8G8R8A8 swap chain.
			class surface
			{
				public:
					// Size in device pixels. Null if the swap chain couldn't be made.
					static std::unique_ptr<surface> create(std::shared_ptr<device> dev, HWND hwnd, int width, int height,
					                                       const surface_options& o = surface_options());
					~surface();
					surface(const surface&) = delete;
					surface& operator=(const surface&) = delete;

					bool resize(int width, int height);
					int width() const;
					int height() const;
					// Valid until the next present() or resize().
					ID3D11Texture2D* back_buffer();
					present_result present(UINT sync_interval = 1);
					// Copies source (same size) into the back buffer and presents.
					present_result present_copy(ID3D11Texture2D* source, UINT sync_interval = 1);
					const std::shared_ptr<device>& owner() const;
					IDXGISwapChain1* swap_chain() const;
					bool stretched() const;
					bool tearing() const;
					// Signalled when the next frame may start (waitable_latency); null otherwise.
					HANDLE frame_wait() const;
					// Remakes the buffers in the new format; false keeps the old mode.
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

			// A swap chain's buffers carry a margin for a growing window; a window can't outgrow its monitor, so width and
			// height (buffers with the margin) stop there, but never below what is needed now.
			void fit_swap_size(HWND hwnd, UINT need_width, UINT need_height, UINT& width, UINT& height);
		} // namespace d3d11
	} // namespace display
} // namespace yurba
