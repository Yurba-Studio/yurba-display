#pragma once

#include "../d2d/shared.h"

#include <yurba/display/gpu/device.h>

#include <d3d11_4.h>

#include <memory>
#include <vector>

namespace yurba
{
	namespace display
	{
		namespace draw
		{
			namespace gpu_backend
			{
				namespace dg = display::gpu;
				using Microsoft::WRL::ComPtr;

				using display::d2d::shared;

				struct backend;

				// Direct3D 11's side of textures that Direct3D 12 or Vulkan draws: a fence both wait on, per Direct3D 11 device.
				class d3d11_bridge
				{
					public:
						static std::shared_ptr<d3d11_bridge> make(dg::device& dev, ID3D11Device* d3d);

						bool of(ID3D11Device* d3d) const { return m_d3d.Get() == d3d; }

						// what Direct3D 11 did so far comes before what dev does with t from now on
						void to_gpu(dg::device& dev, dg::texture& t);
						// dev's work with t is sent and comes before what Direct3D 11 does from now on
						void to_d3d11(dg::device& dev, dg::texture& t);

						void copy(ID3D11Texture2D* to, ID3D11Texture2D* from);

						// A shared copy and how the device sees it.
						struct twin
						{
								ComPtr<ID3D11Texture2D> d3d11;
								std::unique_ptr<dg::texture> opened;
						};

						// of this size, one let go earlier if there is one; empty when it can't be made
						twin take_twin(dg::device& dev, uint32_t width, uint32_t height);
						void keep_twin(twin t);

						void drop_twins() { m_twins.clear(); }

					private:
						ComPtr<ID3D11Device> m_d3d;
						ComPtr<ID3D11DeviceContext4> m_context;
						ComPtr<ID3D11Fence> m_fence;
						std::unique_ptr<dg::fence> m_opened;
						uint64_t m_value = 0;
						std::vector<twin> m_twins;
				};

				// A BGRA texture of the backend's device. One made from a Direct3D 11 texture shows that texture, read and drawn
				// through a shared copy where the API can't use it itself.
				class gpu_texture : public std::enable_shared_from_this<gpu_texture>
				{
					public:
						uint32_t width() const { return m_texture->desc().width; }

						uint32_t height() const { return m_texture->desc().height; }

						bool readable() const { return (m_texture->desc().usage & dg::texture_sampled) != 0; }

						dg::texture& get() const { return *m_texture; }

						bool external() const { return m_bridge != nullptr; }

					private:
						friend struct backend;

						std::unique_ptr<dg::texture> m_texture;

						// the Direct3D 11 texture and what is shared of it: itself, or a copy
						std::shared_ptr<d3d11_bridge> m_bridge;
						ComPtr<ID3D11Texture2D> m_source;
						ComPtr<ID3D11Texture2D> m_shared;
						// the backend's device has it, and drew into it
						bool m_held = false;
						bool m_overwritten = false;
						bool m_written = false;
				};

				using texture_ptr = std::shared_ptr<gpu_texture>;
			} // namespace gpu_backend
		} // namespace draw
	} // namespace display
} // namespace yurba
