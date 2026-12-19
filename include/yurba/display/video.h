#pragma once

#include <d3d11.h>
#include <wrl/client.h>
#include <cstdint>
#include <utility>

namespace yurba
{
	namespace display
	{
		// The Direct3D 11 device drawing runs on: video frames and textures shared with drawing are made on it. Read together
		// with its generation; null without a device.
		Microsoft::WRL::ComPtr<ID3D11Device> frame_device(uint64_t* generation = nullptr);

		// A video frame: a BGRA texture on the process's device of that generation. view is what a renderer made of the texture
		// (a drawing backend's bitmap), kept with it until the texture changes.
		struct video_frame
		{
				Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
				uint64_t generation = 0;
				Microsoft::WRL::ComPtr<IUnknown> view;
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
				virtual void keep_view(ID3D11Texture2D* texture, Microsoft::WRL::ComPtr<IUnknown> view) = 0;

				// the device px the frames are shown at, so they can be decoded smaller
				virtual void drawn_at(double /*width*/, double /*height*/) {}

				virtual void canvas_reads() {}
		};

		// A video_source's frame, guarded by the source's lock.
		struct frame_slot
		{
				Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
				uint64_t generation = 0;
				Microsoft::WRL::ComPtr<IUnknown> view;

				void set(Microsoft::WRL::ComPtr<ID3D11Texture2D> t, uint64_t gen)
				{
					texture = std::move(t);
					generation = gen;
					view.Reset();
				}

				void reset() { set(nullptr, 0); }

				video_frame frame() const { return {texture, generation, view}; }

				void keep_view(ID3D11Texture2D* t, Microsoft::WRL::ComPtr<IUnknown> v)
				{
					if(t && t == texture.Get()) view = std::move(v);
				}

				// width x height BGRA pixels in; the texture is made anew when the size or the device changed
				bool upload(UINT width, UINT height, const void* bgra, UINT pitch);
				UINT width() const;
				UINT height() const;
		};
	} // namespace display
} // namespace yurba
