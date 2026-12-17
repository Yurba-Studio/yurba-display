#include "swap_chain.h"

namespace yurba
{
	namespace display
	{
		namespace detail
		{
			namespace
			{
				// Window and handle swap chains: unscaled if asked, stretched where the driver can't.
				template<class Make>
				bool make_scaled(const swap_chain_request& r, DXGI_SWAP_CHAIN_DESC1& desc, swap_chain& out, Make make)
				{
					desc.Scaling = r.no_scaling ? DXGI_SCALING_NONE : DXGI_SCALING_STRETCH;

					HRESULT hr = make();

					if(FAILED(hr) && r.no_scaling)
					{
						desc.Scaling = DXGI_SCALING_STRETCH;
						out.stretched = true;
						hr = make();
					}

					return SUCCEEDED(hr);
				}
			} // namespace

			bool make_swap_chain(const swap_chain_request& r, DXGI_SWAP_CHAIN_DESC1& desc, bool transparent, swap_chain& out)
			{
				const bool alpha = transparent && r.target != swap_target::window;
				desc.AlphaMode = alpha ? DXGI_ALPHA_MODE_PREMULTIPLIED : DXGI_ALPHA_MODE_IGNORE;

				switch(r.target)
				{
				case swap_target::handle:
				{
					ComPtr<IDXGIFactoryMedia> media;
					if(FAILED(r.factory->QueryInterface(IID_PPV_ARGS(&media)))) return false;

					return make_scaled(
						r, desc, out,
						[&] { return media->CreateSwapChainForCompositionSurfaceHandle(r.device, r.handle, &desc, nullptr, &out.swap); });
				}

				case swap_target::composition:
					if(!r.composition) return false;
					desc.Scaling = DXGI_SCALING_STRETCH;

					if(FAILED(r.factory->CreateSwapChainForComposition(r.device, &desc, nullptr, &out.swap))) return false;

					if(FAILED(r.composition->CreateTargetForHwnd(r.hwnd, TRUE, &out.target)) ||
					   FAILED(r.composition->CreateVisual(&out.visual)))
						return false;

					out.visual->SetContent(out.swap.Get());
					out.target->SetRoot(out.visual.Get());
					r.composition->Commit();

					return true;

				case swap_target::window:
					if(!make_scaled(r, desc, out, [&]
					                { return r.factory->CreateSwapChainForHwnd(r.device, r.hwnd, &desc, nullptr, nullptr, &out.swap); }))
						return false;

					// full screen is a borderless window (window::set_fullscreen), not DXGI's exclusive mode
					r.factory->MakeWindowAssociation(r.hwnd, DXGI_MWA_NO_ALT_ENTER | DXGI_MWA_NO_WINDOW_CHANGES);
					return true;
				}
				return false;
			}

			bool tearing_supported(IDXGIFactory2* factory)
			{
				ComPtr<IDXGIFactory5> f5;
				BOOL allowed = FALSE;
				return SUCCEEDED(factory->QueryInterface(IID_PPV_ARGS(&f5))) &&
				       SUCCEEDED(f5->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &allowed, sizeof(allowed))) && allowed;
			}

			DXGI_FORMAT format_of(color_mode c)
			{
				switch(c)
				{
				case color_mode::sdr10:
				case color_mode::hdr10:
					return DXGI_FORMAT_R10G10B10A2_UNORM;
				case color_mode::scrgb:
					return DXGI_FORMAT_R16G16B16A16_FLOAT;
				default:
					return DXGI_FORMAT_B8G8R8A8_UNORM;
				}
			}

			bool apply_color(IDXGISwapChain1* swap, color_mode c)
			{
				const DXGI_COLOR_SPACE_TYPE space = c == color_mode::hdr10   ? DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020
				                                    : c == color_mode::scrgb ? DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709
				                                                             : DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;

				ComPtr<IDXGISwapChain3> s3;
				UINT support = 0;
				if(FAILED(swap->QueryInterface(IID_PPV_ARGS(&s3))) || FAILED(s3->CheckColorSpaceSupport(space, &support)) ||
				   !(support & DXGI_SWAP_CHAIN_COLOR_SPACE_SUPPORT_FLAG_PRESENT))
					return false;

				return SUCCEEDED(s3->SetColorSpace1(space));
			}

			bool apply_metadata(IDXGISwapChain1* swap, const hdr_metadata& m)
			{
				ComPtr<IDXGISwapChain4> s4;
				if(FAILED(swap->QueryInterface(IID_PPV_ARGS(&s4)))) return false;

				// BT.2020 primaries and D65 white in units of 0.00002
				DXGI_HDR_METADATA_HDR10 h{};
				h.RedPrimary[0] = 35400;
				h.RedPrimary[1] = 14600;
				h.GreenPrimary[0] = 8500;
				h.GreenPrimary[1] = 39850;
				h.BluePrimary[0] = 6550;
				h.BluePrimary[1] = 2300;
				h.WhitePoint[0] = 15635;
				h.WhitePoint[1] = 16450;

				h.MaxMasteringLuminance = UINT(m.max_luminance);
				h.MinMasteringLuminance = UINT(m.min_luminance * 10000); // units of 0.0001 nits
				h.MaxContentLightLevel = UINT16(m.max_content_light);
				h.MaxFrameAverageLightLevel = UINT16(m.max_frame_average);

				return SUCCEEDED(s4->SetHDRMetaData(DXGI_HDR_METADATA_TYPE_HDR10, sizeof(h), &h));
			}

			present_result present_result_of(HRESULT hr, bool device_removed)
			{
				if(SUCCEEDED(hr)) return present_result::ok;

				const bool lost = hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET || device_removed;
				return lost ? present_result::lost : present_result::failed;
			}
		} // namespace detail

		bool tearing_supported()
		{
			detail::ComPtr<IDXGIFactory2> f;
			return SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&f))) && detail::tearing_supported(f.Get());
		}
	} // namespace display
} // namespace yurba
