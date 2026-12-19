#include <yurba/display/video.h>
#include "shared.h"

namespace yurba
{
	namespace display
	{
		Microsoft::WRL::ComPtr<ID3D11Device> frame_device(uint64_t* generation)
		{
			return generation ? d2d::shared::get().d3d_device(generation) : d2d::shared::get().d3d_device();
		}

		bool frame_slot::upload(UINT width, UINT height, const void* bgra, UINT pitch)
		{
			if(!width || !height || !bgra) return false;

			uint64_t gen = 0;
			Microsoft::WRL::ComPtr<ID3D11Device> dev = d2d::shared::get().d3d_device(&gen);
			if(!dev) return false;

			if(!texture || gen != generation || width != this->width() || height != this->height())
			{
				D3D11_TEXTURE2D_DESC desc = {};
				desc.Width = width;
				desc.Height = height;
				desc.MipLevels = 1;
				desc.ArraySize = 1;
				desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
				desc.SampleDesc.Count = 1;
				desc.Usage = D3D11_USAGE_DEFAULT;
				desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;

				D3D11_SUBRESOURCE_DATA data = {bgra, pitch, 0};
				Microsoft::WRL::ComPtr<ID3D11Texture2D> made;
				if(FAILED(dev->CreateTexture2D(&desc, &data, &made))) return false;

				set(made, gen);
				return true;
			}

			Microsoft::WRL::ComPtr<ID3D11DeviceContext> ctx;
			dev->GetImmediateContext(&ctx);

			d2d::shared::context_lock lock;
			ctx->UpdateSubresource(texture.Get(), 0, nullptr, bgra, pitch, 0);

			return true;
		}

		UINT frame_slot::width() const
		{
			D3D11_TEXTURE2D_DESC desc = {};
			if(texture) texture->GetDesc(&desc);
			return desc.Width;
		}

		UINT frame_slot::height() const
		{
			D3D11_TEXTURE2D_DESC desc = {};
			if(texture) texture->GetDesc(&desc);
			return desc.Height;
		}
	} // namespace display
} // namespace yurba
