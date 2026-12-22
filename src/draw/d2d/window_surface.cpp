#include "shared.h"
#include <algorithm>
#include <cstdio>
#include <cstdlib>

namespace yurba
{
	namespace display
	{
		namespace d2d
		{
			namespace
			{
				// YURBA_DISPLAY_D2D_LOG=<file>
				void log_failure(const char* what, HRESULT hr)
				{
					static const char* path = getenv("YURBA_DISPLAY_D2D_LOG");
					if(!path || SUCCEEDED(hr)) return;

					FILE* f = nullptr;
					if(fopen_s(&f, path, "a") == 0 && f)
					{
						fprintf(f, "%s: 0x%08lX\n", what, static_cast<unsigned long>(hr));
						fclose(f);
					}
				}
			} // namespace

			// spare buffer pixels, so a growing window shows the margin colour, not black; YURBA_DISPLAY_SWAP_MARGIN overrides
			static const UINT swap_margin = []
			{
				const char* v = getenv("YURBA_DISPLAY_SWAP_MARGIN");
				return v ? static_cast<UINT>(std::clamp(atoi(v), 0, 1000)) : 160u;
			}();

			window_surface::window_surface(HWND hwnd) : m_hwnd(hwnd), m_margin(swap_margin)
			{
			}

			window_surface::~window_surface()
			{
				release();
			}

			void window_surface::release()
			{
				m_frame.Reset();
				m_spare.Reset();
				m_swap.reset();
				m_swap_width = 0;
				m_swap_height = 0;
				m_complete = false;
			}

			ComPtr<ID2D1Bitmap1> window_surface::make_frame(ID2D1DeviceContext5* dc, UINT width, UINT height)
			{
				ComPtr<ID2D1Bitmap1> ret;

				// opaque, so text uses ClearType
				dc->CreateBitmap(D2D1::SizeU(width, height), nullptr, 0,
				                 D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET,
				                                         D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE)),
				                 &ret);

				return ret;
			}

			bool window_surface::prepare(UINT width, UINT height)
			{
				shared& g = shared::get();

				width = std::max(1u, width);
				height = std::max(1u, height);

				if(m_generation != g.generation())
				{
					release();
					m_generation = g.generation();
				}

				ID2D1DeviceContext5* dc = g.thread_context();
				if(!dc) return false;

				if(m_frame && width == m_width && height == m_height) return true;

				ComPtr<ID2D1Bitmap1> frame = make_frame(dc, width, height);
				if(!frame) return false;

				m_spare.Reset();

				if(m_frame && m_complete)
				{
					UINT w = std::min(width, m_width);
					UINT h = std::min(height, m_height);
					D2D1_POINT_2U at = D2D1::Point2U(0, 0);
					D2D1_RECT_U src = D2D1::RectU(0, 0, w, h);

					frame->CopyFromBitmap(&at, m_frame.Get(), &src);
				}

				m_frame = frame;
				m_width = width;
				m_height = height;
				m_complete = false;

				return true;
			}

			ID2D1DeviceContext5* window_surface::begin_draw()
			{
				if(!m_frame) return nullptr;

				m_dc = shared::get().thread_context();
				if(!m_dc) return nullptr;

				m_dc->SetTarget(m_frame.Get());
				m_dc->BeginDraw();
				m_dc->SetTransform(D2D1::Matrix3x2F::Identity());

				return m_dc;
			}

			bool window_surface::end_draw()
			{
				if(!m_dc) return false;

				HRESULT hr = m_dc->EndDraw();
				m_dc->SetTarget(nullptr);

				// another thread may have lost the device meanwhile
				bool stale = shared::get().generation_of(m_dc) != shared::get().generation();
				m_dc = nullptr;

				if(hr == D2DERR_RECREATE_TARGET)
				{
					shared::get().device_lost(m_generation);
					release();
					return false;
				}

				if(stale)
				{
					release();
					return false;
				}

				return SUCCEEDED(hr);
			}

			bool window_surface::scroll(int dx, int dy)
			{
				if(!m_frame || !m_complete) return false;
				if(std::abs(dx) >= static_cast<int>(m_width) || std::abs(dy) >= static_cast<int>(m_height)) return false;

				ID2D1DeviceContext5* dc = shared::get().thread_context();
				if(!dc) return false;

				if(!m_spare)
				{
					m_spare = make_frame(dc, m_width, m_height);
					if(!m_spare) return false;
				}

				// a bitmap can't be copied onto itself
				int sx = std::max(0, -dx);
				int sy = std::max(0, -dy);
				int tx = std::max(0, dx);
				int ty = std::max(0, dy);

				UINT w = m_width - std::abs(dx);
				UINT h = m_height - std::abs(dy);

				D2D1_POINT_2U at = D2D1::Point2U(tx, ty);
				D2D1_RECT_U src = D2D1::RectU(sx, sy, sx + w, sy + h);

				if(FAILED(m_spare->CopyFromBitmap(&at, m_frame.Get(), &src))) return false;

				std::swap(m_frame, m_spare);
				return true;
			}

			bool window_surface::make_swap_chain()
			{
				ComPtr<ID3D11Device> d3d = shared::get().d3d_device();
				if(!d3d) return false;

				// the device's frame latency stays as it is; Direct2D's lock is taken by the callers
				auto device = d3d11::device::adopt(d3d.Get(), {}, {}, 0);
				if(!device) return false;

				UINT width = m_width + m_margin;
				UINT height = m_height + m_margin;

				d3d11::fit_swap_size(m_hwnd, m_width, m_height, width, height);

				// drawn whole every frame; buffers larger than the window are not stretched, so they are resized less often
				d3d11::surface_options o;
				o.composition = false;
				o.discard = true;
				o.no_scaling = true;

				m_swap = d3d11::surface::create(device, m_hwnd, (int) width, (int) height, o);
				if(!m_swap)
				{
					log_failure("CreateSwapChainForHwnd", E_FAIL);
					return false;
				}

				// some drivers lack DXGI_SCALING_NONE: then no spare margin
				m_stretch = m_swap->stretched();
				if(m_stretch && !m_swap->resize((int) m_width, (int) m_height))
				{
					m_swap.reset();
					return false;
				}

				m_swap_width = (UINT) m_swap->width();
				m_swap_height = (UINT) m_swap->height();

				return true;
			}

			bool window_surface::present()
			{
				if(!m_frame || !IsWindow(m_hwnd)) return false;
				if(!m_swap && !make_swap_chain()) return false;

				UINT margin = m_stretch ? 0 : m_margin;
				const bool wrong_size = m_stretch ? m_swap_width != m_width || m_swap_height != m_height
				                                  : m_swap_width < m_width || m_swap_height < m_height ||
				                                        m_swap_width > m_width + 2 * margin || m_swap_height > m_height + 2 * margin;

				if(wrong_size)
				{
					UINT new_width = m_width + margin;
					UINT new_height = m_height + margin;

					if(!m_stretch) d3d11::fit_swap_size(m_hwnd, m_width, m_height, new_width, new_height);

					if(!m_swap->resize((int) new_width, (int) new_height))
					{
						m_swap.reset();
						if(!make_swap_chain()) return false;
					}
					else
					{
						m_swap_width = new_width;
						m_swap_height = new_height;
					}
				}

				ID2D1DeviceContext5* dc = shared::get().thread_context();
				ComPtr<IDXGISurface> surface;
				ComPtr<ID2D1Bitmap1> back;
				if(!dc) return false;

				ID3D11Texture2D* buffer = m_swap->back_buffer();
				HRESULT hr = buffer ? buffer->QueryInterface(IID_PPV_ARGS(&surface)) : E_FAIL;
				log_failure("GetBuffer", hr);
				if(FAILED(hr)) return false;

				hr = dc->CreateBitmapFromDxgiSurface(
					surface.Get(),
					D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
				                            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE)),
					&back);
				log_failure("CreateBitmapFromDxgiSurface", hr);
				if(FAILED(hr)) return false;

				// drawn whole: flip buffers keep nothing, and the formats differ for a copy
				dc->SetTarget(back.Get());
				dc->BeginDraw();
				dc->SetTransform(D2D1::Matrix3x2F::Identity());

				if(!m_stretch && (m_swap_width > m_width || m_swap_height > m_height)) dc->Clear(m_margin_color);

				D2D1_RECT_F all = D2D1::RectF(0, 0, static_cast<float>(m_width), static_cast<float>(m_height));

				dc->DrawBitmap(m_frame.Get(), &all, 1.0f, D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR, &all, nullptr);

				if(m_overlay)
				{
					dc->PushAxisAlignedClip(all, D2D1_ANTIALIAS_MODE_ALIASED);
					m_overlay(dc, m_frame.Get());
					dc->SetTransform(D2D1::Matrix3x2F::Identity());
					dc->PopAxisAlignedClip();
				}

				hr = dc->EndDraw();
				dc->SetTarget(nullptr);
				log_failure("EndDraw (present)", hr);

				back.Reset();
				surface.Reset();

				if(hr == D2DERR_RECREATE_TARGET)
				{
					shared::get().device_lost(m_generation);
					release();
					return false;
				}

				auto presented = m_swap->present(0);
				if(presented != present_result::ok) log_failure("Present", E_FAIL);

				if(presented == present_result::lost)
				{
					shared::get().device_lost(m_generation);
					release();
					return false;
				}

				return presented == present_result::ok;
			}
		} // namespace d2d
	} // namespace display
} // namespace yurba
