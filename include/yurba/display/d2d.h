#pragma once

#include "d3d11.h"
#include <d2d1_3.h>
#include <dwrite_3.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>

namespace yurba
{
	namespace display
	{
		namespace d2d
		{
			using Microsoft::WRL::ComPtr;

			// The process's device: Direct2D, video decoders and swap chains all use it, so textures pass between them
			// without copies. A lost device is recreated and generation() changes; older GPU resources must not be used.
			class shared
			{
				public:
					static shared& get();

					// before the device is made; a game's GPU, so shared textures stay on one GPU
					void prefer_adapter(uint64_t luid) { m_prefer_luid = luid; }

					// (HighPart << 32) | LowPart
					uint64_t adapter_luid();

					ID2D1Factory5* factory() const { return m_factory.Get(); }

					IDWriteFactory5* dwrite() const { return m_dwrite.Get(); }

					IWICImagingFactory2* wic() const { return m_wic.Get(); }

					// Draws into width x height premultiplied BGRA pixels in software, without the GPU device.
					bool paint_pixels(uint32_t* pixels, int width, int height, const std::function<void(ID2D1DeviceContext5*)>& draw);

					// returned as references so a device lost meanwhile stays alive for the caller
					ComPtr<ID2D1Device4> device();
					ComPtr<ID3D11Device> d3d_device();
					// the device and its generation read together
					ComPtr<ID3D11Device> d3d_device(uint64_t* generation);

					uint64_t generation() const { return m_generation.load(); }

					// on D2DERR_RECREATE_TARGET or a lost swap chain
					void device_lost(uint64_t generation);
					UINT max_bitmap_size();

					// no GPU, or YURBA_DISPLAY_D2D=warp
					bool is_warp() const { return m_warp; }

					// any thread: frees Direct2D caches unused for unused_ms and the driver's temporary memory (IDXGIDevice3::Trim)
					void trim(UINT unused_ms);
					// this process's GPU memory use: local (system memory on an integrated GPU) and non-local
					void gpu_memory(uint64_t& local, uint64_t& non_local);

					// device pixels, 96 DPI, grayscale text
					ID2D1DeviceContext5* thread_context();
					ComPtr<ID2D1DeviceContext5> new_context(uint64_t* generation = nullptr);
					// tag dc's resources with this, not generation(), which may already be newer; 0 if lost
					uint64_t generation_of(ID2D1DeviceContext* dc);

					// Holds the device's immediate context, which Direct2D uses on other threads.
					class context_lock
					{
						public:
							context_lock();
							~context_lock();
							context_lock(const context_lock&) = delete;
							context_lock& operator=(const context_lock&) = delete;

						private:
							ComPtr<ID2D1Multithread> m;
					};

				private:
					shared();
					bool create_device();

					uint64_t m_prefer_luid = 0;
					ComPtr<ID2D1Factory5> m_factory;
					ComPtr<IDWriteFactory5> m_dwrite;
					ComPtr<IWICImagingFactory2> m_wic;
					std::mutex m_lock; // guards the device
					ComPtr<ID3D11Device> m_d3d;
					ComPtr<ID2D1Device4> m_device;
					std::atomic<uint64_t> m_generation{1};
					bool m_warp = false;
					UINT m_max_size = 0;
			};

			// A video frame: a BGRA texture on shared()'s device of that generation. view is what a renderer made of the texture
			// (a Direct2D bitmap), kept with it until the texture changes.
			struct video_frame
			{
					ComPtr<ID3D11Texture2D> texture;
					uint64_t generation = 0;
					ComPtr<IUnknown> view;
			};

			// Something that shows video: a player, a camera, frames from another process.
			class video_source
			{
				public:
					virtual ~video_source() = default;
					// the newest frame into the texture; false if there was none
					virtual bool take_frame() = 0;
					virtual bool frame_ready() const = 0;
					// a null texture without a frame
					virtual video_frame current_frame() = 0;
					virtual void keep_view(ID3D11Texture2D* texture, ComPtr<IUnknown> view) = 0;

					// the device px the frames are shown at, so they can be decoded smaller
					virtual void drawn_at(double /*width*/, double /*height*/) {}

					virtual void canvas_reads() {}
			};

			// A video_source's frame, guarded by the source's lock.
			struct frame_slot
			{
					ComPtr<ID3D11Texture2D> texture;
					uint64_t generation = 0;
					ComPtr<IUnknown> view;

					void set(ComPtr<ID3D11Texture2D> t, uint64_t gen)
					{
						texture = std::move(t);
						generation = gen;
						view.Reset();
					}

					void reset() { set(nullptr, 0); }

					video_frame frame() const { return {texture, generation, view}; }

					void keep_view(ID3D11Texture2D* t, ComPtr<IUnknown> v)
					{
						if(t && t == texture.Get()) view = std::move(v);
					}

					// width x height BGRA pixels in; the texture is made anew when the size or the device changed
					bool upload(UINT width, UINT height, const void* bgra, UINT pitch);
					UINT width() const;
					UINT height() const;
			};

			// The frame as a bitmap of dc, whose resources are of generation; null without a frame on that device.
			ComPtr<ID2D1Bitmap1> frame_bitmap(ID2D1DeviceContext5* dc, uint64_t generation, video_source& source);
			// Draws the frame into dst and tells the source the size it was drawn at.
			void draw_frame(ID2D1DeviceContext5* dc, uint64_t generation, video_source& source, const D2D1_RECT_F& dst);

			// A swap chain's buffers carry a margin for a growing window; a window can't outgrow its monitor, so width and
			// height (buffers with the margin) stop there, but never below what is needed now.
			void fit_swap_size(HWND hwnd, UINT need_width, UINT need_height, UINT& width, UINT& height);

			// A window's frame presented through a flip-model swap chain; WM_PAINT draws nothing.
			class window_surface
			{
				public:
					explicit window_surface(HWND hwnd);
					~window_surface();
					window_surface(const window_surface&) = delete;
					window_surface& operator=(const window_surface&) = delete;

					// device px; complete() is false after the frame was recreated, so everything must be drawn
					bool prepare(UINT width, UINT height);

					bool complete() const { return m_complete; }

					void set_complete() { m_complete = true; }

					ID2D1Bitmap1* frame() const { return m_frame.Get(); }

					UINT width() const { return m_width; }

					UINT height() const { return m_height; }

					// end_draw() is false if the device was lost; the next prepare() recreates everything
					ID2D1DeviceContext5* begin_draw();
					bool end_draw();

					// device px; false means everything must be drawn
					bool scroll(int dx, int dy);

					bool present();

					// shown briefly while the window grows
					void set_margin_color(const D2D1_COLOR_F& color) { m_margin_color = color; }

					// extra buffer px kept for a growing window (the default: 160, YURBA_DISPLAY_SWAP_MARGIN); call before the
					// first present(). A narrow strip's buffers would be mostly margin.
					void set_margin(UINT px) { m_margin = px; }

					void release();

					// drawn over the frame on every present(); frame is what backdrop filters read
					void set_overlay(std::function<void(ID2D1DeviceContext5* dc, ID2D1Bitmap1* frame)> fn) { m_overlay = std::move(fn); }

				private:
					HWND m_hwnd;
					UINT m_width = 0;
					UINT m_height = 0;
					bool m_complete = false;
					uint64_t m_generation = 0;
					ID2D1DeviceContext5* m_dc = nullptr;
					ComPtr<ID2D1Bitmap1> m_frame;
					ComPtr<ID2D1Bitmap1> m_spare;
					std::unique_ptr<d3d11::surface> m_swap;
					UINT m_swap_width = 0;
					UINT m_swap_height = 0;
					bool m_stretch = false; // no spare margin
					UINT m_margin;
					D2D1_COLOR_F m_margin_color = {1, 1, 1, 1};
					std::function<void(ID2D1DeviceContext5*, ID2D1Bitmap1*)> m_overlay;

					ComPtr<ID2D1Bitmap1> make_frame(ID2D1DeviceContext5* dc, UINT width, UINT height);
					bool make_swap_chain();
			};
		} // namespace d2d
	} // namespace display
} // namespace yurba
