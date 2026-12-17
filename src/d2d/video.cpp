#include <yurba/display/d2d.h>
#include <cmath>

namespace yurba
{
	namespace display
	{
		namespace d2d
		{
			bool frame_slot::upload(UINT width, UINT height, const void* bgra, UINT pitch)
			{
				if(!width || !height || !bgra) return false;

				uint64_t gen = 0;
				ComPtr<ID3D11Device> dev = shared::get().d3d_device(&gen);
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
					ComPtr<ID3D11Texture2D> made;
					if(FAILED(dev->CreateTexture2D(&desc, &data, &made))) return false;

					set(made, gen);
					return true;
				}

				ComPtr<ID3D11DeviceContext> ctx;
				dev->GetImmediateContext(&ctx);

				shared::context_lock lock;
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

			ComPtr<ID2D1Bitmap1> frame_bitmap(ID2D1DeviceContext5* dc, uint64_t generation, video_source& source)
			{
				ComPtr<ID2D1Bitmap1> bitmap;
				if(!dc) return bitmap;

				video_frame f = source.current_frame();
				if(!f.texture || !generation || f.generation != generation) return bitmap;
				if(f.view && SUCCEEDED(f.view.As(&bitmap))) return bitmap;

				ComPtr<IDXGISurface> surface;
				const D2D1_BITMAP_PROPERTIES1 props = D2D1::BitmapProperties1(
					D2D1_BITMAP_OPTIONS_NONE, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE));
				if(FAILED(f.texture.As(&surface)) || FAILED(dc->CreateBitmapFromDxgiSurface(surface.Get(), &props, &bitmap)))
					return nullptr;

				source.keep_view(f.texture.Get(), bitmap);
				return bitmap;
			}

			void draw_frame(ID2D1DeviceContext5* dc, uint64_t generation, video_source& source, const D2D1_RECT_F& dst)
			{
				ComPtr<ID2D1Bitmap1> bitmap = frame_bitmap(dc, generation, source);
				if(!bitmap) return;

				D2D1_MATRIX_3X2_F m;
				dc->GetTransform(&m);

				source.drawn_at((dst.right - dst.left) * std::hypot(m._11, m._12), (dst.bottom - dst.top) * std::hypot(m._21, m._22));

				dc->DrawBitmap(bitmap.Get(), &dst, 1.0f, D2D1_INTERPOLATION_MODE_LINEAR, nullptr, nullptr);
			}
		} // namespace d2d
	} // namespace display
} // namespace yurba
