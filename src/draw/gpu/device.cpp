#include "gpu.h"
#include "bitmap.h"
#include "context.h"
#include "../cpu/cpu.h"

namespace yurba
{
	namespace display
	{
		namespace draw
		{
			namespace gpu_backend
			{
				namespace
				{
					// what Direct3D 12 and Vulkan on it take
					constexpr uint32_t k_max_side = 16384;

					void adapter_memory(uint64_t luid, uint64_t& local, uint64_t& non_local)
					{
						local = non_local = 0;

						const LUID id{static_cast<DWORD>(luid), static_cast<LONG>(luid >> 32)};
						ComPtr<IDXGIFactory4> factory;
						ComPtr<IDXGIAdapter3> adapter;
						if(FAILED(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory))) ||
						   FAILED(factory->EnumAdapterByLuid(id, IID_PPV_ARGS(&adapter))))
							return;

						DXGI_QUERY_VIDEO_MEMORY_INFO info{};
						if(SUCCEEDED(adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info))) local = info.CurrentUsage;
						if(SUCCEEDED(adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_NON_LOCAL, &info)))
							non_local = info.CurrentUsage;
					}

					// Contexts drawing through display::gpu; GDI device contexts and memory go to the
					// cpu backend.
					class gpu_device : public device
					{
						public:
							explicit gpu_device(dg::api api) : m_api(api) {}

							uint64_t generation() const override { return shared::get().generation(); }

							void lost(uint64_t generation) override { shared::get().device_lost(generation); }

							uint32_t max_bitmap_size() override { return here().generation ? k_max_side : shared::get().max_bitmap_size(); }

							bool software() const override
							{
								const host h = here();
								return h.generation ? h.warp : shared::get().is_warp();
							}

							void trim(uint32_t unused_ms) override
							{
								if(m_api != dg::api::d3d11)
								{
									draw::device_lock lock;
									if(std::shared_ptr<backend> b = current(m_api, shared::get().generation())) b->trim();
								}

								shared::get().trim(unused_ms);
							}

							uint64_t adapter_luid() override
							{
								const host h = here();
								return h.generation ? h.luid : shared::get().adapter_luid();
							}

							void gpu_memory(uint64_t& local, uint64_t& non_local) override
							{
								const host h = here();
								if(h.generation)
									adapter_memory(h.luid, local, non_local);
								else
									shared::get().gpu_memory(local, non_local);
							}

							context& thread_context() override
							{
								thread_local std::unique_ptr<gpu_context> by_api[3];
								std::unique_ptr<gpu_context>& c = by_api[static_cast<size_t>(m_api)];
								if(!c || c->generation() != shared::get().generation()) c = std::make_unique<gpu_context>(m_api);
								return *c;
							}

							std::unique_ptr<context> new_context() override
							{
								if(!here().generation && !shared::get().d3d_device()) return nullptr;

								return std::make_unique<gpu_context>(m_api);
							}

							bool paint_pixels(uint32_t* pixels, int width, int height, const std::function<void(context&)>& draw) override
							{
								return cpu::backend_device().paint_pixels(pixels, width, height, draw);
							}

							std::unique_ptr<window_surface> create_window_surface(HWND hwnd) override
							{
								return new_window_surface(hwnd, m_api);
							}

							std::unique_ptr<dc_target> create_dc_target() override { return cpu::backend_device().create_dc_target(); }

							std::unique_ptr<shared_picture> create_shared_picture(uint32_t width, uint32_t height) override
							{
								if(!here().generation) return nullptr;

								std::shared_ptr<backend> b = current(m_api, shared::get().generation());
								texture_ptr t = b ? b->create(width, height, false, nullptr, 0, false) : nullptr;
								return t ? std::make_unique<gpu_shared_picture>(std::move(b), std::move(t)) : nullptr;
							}

						private:
							dg::api m_api;

							// the program's device, if this generation draws on one
							static host here() { return host_of(shared::get().generation()); }
					};
				} // namespace

				dg::api api_in_use(dg::api api)
				{
					std::shared_ptr<backend> b = current(api, shared::get().generation());
					return b ? b->dev->kind() : dg::api::d3d11;
				}

				device& backend_device(dg::api api)
				{
					static gpu_device all[] = {gpu_device(dg::api::d3d11), gpu_device(dg::api::d3d12), gpu_device(dg::api::vulkan)};
					return all[static_cast<size_t>(api)];
				}

				device* hosted_device(uint64_t generation)
				{
					const host h = host_of(generation);
					return h.generation ? &backend_device(h.api) : nullptr;
				}
			} // namespace gpu_backend
		} // namespace draw
	} // namespace display
} // namespace yurba
