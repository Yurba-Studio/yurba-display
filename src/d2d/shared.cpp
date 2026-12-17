#include <yurba/display/d2d.h>
#include <dxgi1_6.h>
#include <algorithm>
#include <cstdlib>

namespace yurba
{
	namespace display
	{
		namespace d2d
		{
			shared& shared::get()
			{
				static shared g;
				return g;
			}

			shared::shared()
			{
				D2D1_FACTORY_OPTIONS options = {};
#ifndef NDEBUG
				if(getenv("YURBA_DISPLAY_D2D_DEBUG")) options.debugLevel = D2D1_DEBUG_LEVEL_INFORMATION;
#endif

				// Callers draw on several threads; a multithreaded factory serializes device access.
				D2D1CreateFactory(D2D1_FACTORY_TYPE_MULTI_THREADED, __uuidof(ID2D1Factory5), &options,
				                  reinterpret_cast<void**>(m_factory.GetAddressOf()));

				DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory5),
				                    reinterpret_cast<IUnknown**>(m_dwrite.GetAddressOf()));

				CoCreateInstance(CLSID_WICImagingFactory2, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&m_wic));
			}

			bool shared::create_device()
			{
				m_d3d.Reset();
				m_device.Reset();

				if(!m_factory) return false;

				d3d11::device::options o;
				const char* mode = getenv("YURBA_DISPLAY_D2D");
				o.force_warp = mode && !_stricmp(mode, "warp");

				// a game's GPU first, so shared textures stay on one GPU
				o.adapter_luid = m_prefer_luid;

				// The GPU that drives the main monitor, unless YURBA_DISPLAY_GPU says "low" (power-saving) or "high" (system
				// default). On a laptop's own screen that is the integrated GPU, so the discrete one and its ~80 MB driver stay
				// out. Drawing on another GPU than the monitor's keeps textures in system memory and copies every frame across.
				const char* gpu = getenv("YURBA_DISPLAY_GPU");
				if(gpu && !_stricmp(gpu, "high"))
					o.choice = display::gpu::system_default;
				else if(gpu && !_stricmp(gpu, "low"))
					o.choice = display::gpu::low_power;

				// Media Foundation's video decoders share this device; Direct2D and the swap chains use it from several threads
				o.video = true;
				o.multithread_protected = true;
				// the swap chains set their own frame latency
				o.max_frame_latency = 0;

				auto made = d3d11::device::create(o);
				if(!made) return false;

				m_d3d = made->d3d();
				m_warp = made->warp();

				ComPtr<IDXGIDevice> dxgi;
				if(FAILED(m_d3d.As(&dxgi))) return false;

				ComPtr<ID2D1Device> device;
				if(FAILED(m_factory->CreateDevice(dxgi.Get(), &device))) return false;
				if(FAILED(device.As(&m_device))) return false;

				m_max_size = 0;
				return true;
			}

			ComPtr<ID2D1Device4> shared::device()
			{
				std::lock_guard<std::mutex> guard(m_lock);
				if(!m_device && !create_device()) return nullptr;
				return m_device;
			}

			ComPtr<ID3D11Device> shared::d3d_device()
			{
				std::lock_guard<std::mutex> guard(m_lock);
				if(!m_device && !create_device()) return nullptr;
				return m_d3d;
			}

			ComPtr<ID3D11Device> shared::d3d_device(uint64_t* generation)
			{
				std::lock_guard<std::mutex> guard(m_lock);
				if(!m_device && !create_device()) return nullptr;
				if(generation) *generation = m_generation.load();
				return m_d3d;
			}

			shared::context_lock::context_lock()
			{
				if(ID2D1Factory5* f = shared::get().factory()) f->QueryInterface(IID_PPV_ARGS(&m));
				if(m) m->Enter();
			}

			shared::context_lock::~context_lock()
			{
				if(m) m->Leave();
			}

			uint64_t shared::adapter_luid()
			{
				ComPtr<ID3D11Device> d3d = d3d_device();
				ComPtr<IDXGIDevice> dxgi;
				ComPtr<IDXGIAdapter> adapter;
				DXGI_ADAPTER_DESC desc;
				if(!d3d || FAILED(d3d.As(&dxgi)) || FAILED(dxgi->GetAdapter(&adapter)) || FAILED(adapter->GetDesc(&desc))) return 0;

				return ((uint64_t) (uint32_t) desc.AdapterLuid.HighPart << 32) | desc.AdapterLuid.LowPart;
			}

			void shared::device_lost(uint64_t generation)
			{
				std::lock_guard<std::mutex> guard(m_lock);
				if(generation != m_generation.load()) return;

				m_device.Reset();
				m_d3d.Reset();
				m_generation++;
			}

			void shared::trim(UINT unused_ms)
			{
				ComPtr<ID2D1Device4> dev;
				ComPtr<ID3D11Device> d3d;
				{
					std::lock_guard<std::mutex> guard(m_lock);
					dev = m_device;
					d3d = m_d3d;
				}

				if(dev) dev->ClearResources(unused_ms);

				ComPtr<IDXGIDevice3> dxgi;
				if(d3d && SUCCEEDED(d3d.As(&dxgi))) dxgi->Trim();
			}

			void shared::gpu_memory(uint64_t& local, uint64_t& non_local)
			{
				local = 0;
				non_local = 0;

				ComPtr<ID3D11Device> d3d = d3d_device();
				ComPtr<IDXGIDevice> dxgi;
				ComPtr<IDXGIAdapter> adapter;
				ComPtr<IDXGIAdapter3> adapter3;
				if(!d3d || FAILED(d3d.As(&dxgi)) || FAILED(dxgi->GetAdapter(&adapter)) || FAILED(adapter.As(&adapter3))) return;

				DXGI_QUERY_VIDEO_MEMORY_INFO info = {};
				if(SUCCEEDED(adapter3->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info))) local = info.CurrentUsage;
				if(SUCCEEDED(adapter3->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_NON_LOCAL, &info))) non_local = info.CurrentUsage;
			}

			bool shared::paint_pixels(uint32_t* pixels, int width, int height, const std::function<void(ID2D1DeviceContext5*)>& draw)
			{
				if(!factory() || !wic() || !pixels || width <= 0 || height <= 0) return false;

				const UINT stride = (UINT) width * 4;
				const UINT bytes = stride * (UINT) height;

				ComPtr<IWICBitmap> bmp;
				if(FAILED(wic()->CreateBitmapFromMemory((UINT) width, (UINT) height, GUID_WICPixelFormat32bppPBGRA, stride, bytes,
				                                        (BYTE*) pixels, &bmp)))
					return false;

				ComPtr<ID2D1RenderTarget> target;
				ComPtr<ID2D1DeviceContext5> dc;
				D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
					D2D1_RENDER_TARGET_TYPE_SOFTWARE, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));

				if(FAILED(factory()->CreateWicBitmapRenderTarget(bmp.Get(), props, &target)) || FAILED(target.As(&dc))) return false;

				dc->SetUnitMode(D2D1_UNIT_MODE_PIXELS);
				dc->SetDpi(96, 96);
				dc->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);

				dc->BeginDraw();
				draw(dc.Get());
				if(FAILED(dc->EndDraw())) return false;

				return SUCCEEDED(bmp->CopyPixels(nullptr, stride, bytes, (BYTE*) pixels));
			}

			UINT shared::max_bitmap_size()
			{
				if(m_max_size) return m_max_size;

				ID2D1DeviceContext5* dc = thread_context();
				m_max_size = dc ? dc->GetMaximumBitmapSize() : 4096;

				return m_max_size;
			}

			namespace
			{
				struct thread_dc
				{
						ComPtr<ID2D1DeviceContext5> dc;
						uint64_t generation = 0;
				};

				thread_local thread_dc t_dc;
			} // namespace

			ID2D1DeviceContext5* shared::thread_context()
			{
				if(t_dc.dc && t_dc.generation == generation()) return t_dc.dc.Get();

				t_dc.generation = 0;
				t_dc.dc = new_context(&t_dc.generation);

				return t_dc.dc.Get();
			}

			ComPtr<ID2D1DeviceContext5> shared::new_context(uint64_t* generation)
			{
				ComPtr<ID2D1DeviceContext5> ret;

				// device and generation read together: another thread may lose the device
				ComPtr<ID2D1Device4> dev;
				uint64_t gen = 0;
				{
					std::lock_guard<std::mutex> guard(m_lock);
					if(!m_device && !create_device()) return ret;
					dev = m_device;
					gen = m_generation.load();
				}

				ComPtr<ID2D1DeviceContext4> dc;
				if(SUCCEEDED(dev->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &dc))) dc.As(&ret);

				if(ret && generation) *generation = gen;

				if(ret)
				{
					// device px; callers scale their own units
					ret->SetUnitMode(D2D1_UNIT_MODE_PIXELS);
					ret->SetDpi(96, 96);
					ret->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
				}

				return ret;
			}

			uint64_t shared::generation_of(ID2D1DeviceContext* dc)
			{
				if(!dc) return 0;
				if(dc == t_dc.dc.Get()) return t_dc.generation;

				// valid while the generation is unchanged: new contexts are only made on the current device
				thread_local ID2D1DeviceContext* last_dc = nullptr;
				thread_local uint64_t last_gen = 0;
				if(dc == last_dc && last_gen == generation()) return last_gen;

				ComPtr<ID2D1Device> dev;
				dc->GetDevice(&dev);

				ComPtr<IUnknown> mine;
				if(dev) dev.As(&mine);

				std::lock_guard<std::mutex> guard(m_lock);

				ComPtr<IUnknown> cur;
				if(m_device) m_device.As(&cur);
				if(!mine || !cur || mine.Get() != cur.Get()) return 0;

				last_dc = dc;
				last_gen = m_generation.load();

				return last_gen;
			}

			void fit_swap_size(HWND hwnd, UINT need_width, UINT need_height, UINT& width, UINT& height)
			{
				MONITORINFO mi = {sizeof mi};
				if(!GetMonitorInfo(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &mi)) return;

				UINT mw = (UINT) std::max(0L, mi.rcMonitor.right - mi.rcMonitor.left);
				UINT mh = (UINT) std::max(0L, mi.rcMonitor.bottom - mi.rcMonitor.top);

				width = std::max(need_width, std::min(width, mw));
				height = std::max(need_height, std::min(height, mh));
			}
		} // namespace d2d
	} // namespace display
} // namespace yurba
