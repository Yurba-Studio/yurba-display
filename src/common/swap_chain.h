#pragma once

#include "adapter.h"
#include <dcomp.h>

namespace yurba
{
	namespace display
	{
		namespace detail
		{
			enum class swap_target
			{
				window,      // CreateSwapChainForHwnd
				composition, // a DirectComposition visual on the window
				handle,      // a composition surface handle, possibly from another process
			};

			struct swap_chain_request
			{
					IDXGIFactory2* factory = nullptr;
					// ID3D11Device, or the ID3D12CommandQueue the swap chain presents on
					IUnknown* device = nullptr;
					swap_target target = swap_target::window;
					HWND hwnd = nullptr;
					IDCompositionDevice* composition = nullptr;
					HANDLE handle = nullptr;
					bool no_scaling = false;
			};

			struct swap_chain
			{
					ComPtr<IDXGISwapChain1> swap;
					ComPtr<IDCompositionTarget> target;
					ComPtr<IDCompositionVisual> visual;
					// no_scaling was asked for but the driver couldn't do it
					bool stretched = false;
			};

			// Fills in Scaling and AlphaMode of desc; returns false if the swap chain couldn't be made.
			bool make_swap_chain(const swap_chain_request& r, DXGI_SWAP_CHAIN_DESC1& desc, bool transparent, swap_chain& out);

			bool tearing_supported(IDXGIFactory2* factory);

			DXGI_FORMAT format_of(color_mode c);
			// Sets the swap chain's colour space for c; false if it can't be shown.
			bool apply_color(IDXGISwapChain1* swap, color_mode c);
			bool apply_metadata(IDXGISwapChain1* swap, const hdr_metadata& m);

			present_result present_result_of(HRESULT hr, bool device_removed);
		} // namespace detail
	} // namespace display
} // namespace yurba
