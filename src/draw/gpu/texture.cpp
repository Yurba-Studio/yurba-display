#include "backend.h"

#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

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
					// an NT handle, closed
					struct shared_handle
					{
							HANDLE h = nullptr;

							shared_handle() = default;
							shared_handle(const shared_handle&) = delete;
							shared_handle& operator=(const shared_handle&) = delete;

							~shared_handle()
							{
								if(h) CloseHandle(h);
							}
					};

					bool share(ID3D11Texture2D* t, shared_handle& out)
					{
						ComPtr<IDXGIResource1> r;
						return SUCCEEDED(t->QueryInterface(IID_PPV_ARGS(&r))) &&
						       SUCCEEDED(
								   r->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, nullptr, &out.h));
					}

					std::unique_ptr<dg::texture> open_shared(dg::device& dev, ID3D11Texture2D* t, const dg::texture_desc& d)
					{
						shared_handle h;
						return share(t, h) ? dev.open_texture(h.h, d) : nullptr;
					}
				} // namespace

				std::shared_ptr<d3d11_bridge> d3d11_bridge::make(dg::device& dev, ID3D11Device* d3d)
				{
					if(!dev.caps().open_textures) return nullptr;

					auto b = std::make_shared<d3d11_bridge>();
					b->m_d3d = d3d;

					ComPtr<ID3D11Device5> d5;
					ComPtr<ID3D11DeviceContext> ctx;
					d3d->GetImmediateContext(&ctx);
					if(FAILED(d3d->QueryInterface(IID_PPV_ARGS(&d5))) || FAILED(ctx.As(&b->m_context))) return nullptr;

					shared_handle h;
					if(FAILED(d5->CreateFence(0, D3D11_FENCE_FLAG_SHARED, IID_PPV_ARGS(&b->m_fence))) ||
					   FAILED(b->m_fence->CreateSharedHandle(nullptr, GENERIC_ALL, nullptr, &h.h)))
						return nullptr;

					b->m_opened = dev.open_fence(h.h);
					return b->m_opened ? b : nullptr;
				}

				void d3d11_bridge::to_gpu(dg::device& dev, dg::texture& t)
				{
					m_context->Signal(m_fence.Get(), ++m_value);
					m_context->Flush();
					dev.acquire(t, *m_opened, m_value);
				}

				void d3d11_bridge::to_d3d11(dg::device& dev, dg::texture& t)
				{
					dev.release(t, *m_opened, ++m_value);
					m_context->Wait(m_fence.Get(), m_value);
				}

				void d3d11_bridge::copy(ID3D11Texture2D* to, ID3D11Texture2D* from)
				{
					m_context->CopySubresourceRegion(to, 0, 0, 0, 0, from, 0, nullptr);
				}

				d3d11_bridge::twin d3d11_bridge::take_twin(dg::device& dev, uint32_t width, uint32_t height)
				{
					for(auto it = m_twins.begin(); it != m_twins.end(); ++it)
					{
						const dg::texture_desc& d = it->opened->desc();
						if(d.width != width || d.height != height) continue;

						twin t = std::move(*it);
						m_twins.erase(it);
						return t;
					}

					D3D11_TEXTURE2D_DESC td{};
					td.Width = width;
					td.Height = height;
					td.MipLevels = 1;
					td.ArraySize = 1;
					td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
					td.SampleDesc.Count = 1;
					td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
					td.MiscFlags = D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_NTHANDLE;

					twin t;
					if(FAILED(m_d3d->CreateTexture2D(&td, nullptr, &t.d3d11))) return {};

					dg::texture_desc d;
					d.fmt = dg::format::bgra8_unorm;
					d.width = width;
					d.height = height;
					d.usage = dg::texture_sampled | dg::texture_render_target;
					t.opened = open_shared(dev, t.d3d11.Get(), d);
					return t;
				}

				void d3d11_bridge::keep_twin(twin t)
				{
					// a window's buffer and a few videos
					if(m_twins.size() >= 4) m_twins.erase(m_twins.begin());

					m_twins.push_back(std::move(t));
				}

				texture_ptr backend::own(std::unique_ptr<dg::texture> t)
				{
					if(!t) return nullptr;

					auto* made = new gpu_texture;
					made->m_texture = std::move(t);

					// the device outlives its textures and is used only under the lock
					return texture_ptr(made,
					                   [owner = shared_from_this()](gpu_texture* gone)
					                   {
										   draw::device_lock lock;
										   const uint64_t bytes = uint64_t(gone->width()) * gone->height() * 4;
										   if(gone->external() && gone->m_shared != gone->m_source)
										   {
											   gone->m_bridge->keep_twin({std::move(gone->m_shared), std::move(gone->m_texture)});
											   delete gone;
											   return;
										   }

										   delete gone;
										   owner->worked(0, bytes);
									   });
				}

				texture_ptr backend::create(uint32_t width, uint32_t height, bool target, const void* pixels, uint32_t pitch, bool zeroed)
				{
					if(!width || !height) return nullptr;

					dg::texture_desc d;
					d.fmt = dg::format::bgra8_unorm;
					d.width = width;
					d.height = height;
					d.usage = dg::texture_sampled | (target ? dg::texture_render_target : 0);

					// a Direct3D 11 device makes textures on any thread, without the lock
					const bool free_threaded = dev->kind() == dg::api::d3d11;
					const bool cleared = !pixels && zeroed && target;

					std::vector<uint8_t> zeros;
					if(!pixels && zeroed && !cleared)
					{
						zeros.resize(size_t(width) * height * 4);
						pixels = zeros.data();
						pitch = width * 4;
					}

					if(free_threaded && !cleared) return own(dev->create_texture(d, pixels, pitch));

					draw::device_lock lock;
					texture_ptr t = own(dev->create_texture(d, pixels, pitch));
					if(t && cleared)
					{
						scope keep(*this);
						dg::targets to;
						to.color[0].tex = &t->get();
						to.count = 1;

						const float none[4] = {};
						dev->cmd().set_targets(to);
						dev->cmd().clear(none, 1.0f, nullptr);
						dev->cmd().set_targets({});
					}

					if(pixels) worked(0, uint64_t(width) * height * 4);
					return t;
				}

				texture_ptr backend::take(uint32_t width, uint32_t height)
				{
					for(auto it = m_spare.begin(); it != m_spare.end(); ++it)
					{
						if(it->texture->width() != width || it->texture->height() != height) continue;

						texture_ptr t = std::move(it->texture);
						m_spare.erase(it);
						return t;
					}

					return create(width, height, true, nullptr, 0, false);
				}

				void backend::keep(texture_ptr t)
				{
					constexpr size_t k_spare = 8;
					constexpr uint64_t k_unused_ms = 2000;

					const uint64_t now = GetTickCount64();
					std::erase_if(m_spare, [now](const spare& s) { return now - s.since > k_unused_ms; });
					if(m_spare.size() >= k_spare) m_spare.erase(m_spare.begin());

					m_spare.push_back({std::move(t), now});
				}

				texture_ptr backend::adopt(ID3D11Texture2D* t, bool overwritten)
				{
					D3D11_TEXTURE2D_DESC td;
					t->GetDesc(&td);
					if(td.Format != DXGI_FORMAT_B8G8R8A8_UNORM || td.SampleDesc.Count != 1 || td.ArraySize != 1) return nullptr;

					dg::texture_desc d;
					d.fmt = dg::format::bgra8_unorm;
					d.width = td.Width;
					d.height = td.Height;
					d.levels = td.MipLevels;
					d.usage = 0;
					if(td.BindFlags & D3D11_BIND_SHADER_RESOURCE) d.usage |= dg::texture_sampled;
					if(td.BindFlags & D3D11_BIND_RENDER_TARGET) d.usage |= dg::texture_render_target;

					draw::device_lock lock;
					if(dev->kind() == dg::api::d3d11) return own(dev->wrap_texture(t, d));

					ComPtr<ID3D11Device> d3d;
					t->GetDevice(&d3d);
					std::shared_ptr<d3d11_bridge> bridge = bridge_to(d3d.Get());
					if(!bridge) return nullptr;

					// a texture shared by an NT handle is opened itself, unless a keyed mutex guards it
					const bool shareable = (td.MiscFlags & D3D11_RESOURCE_MISC_SHARED_NTHANDLE) &&
					                       !(td.MiscFlags & D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX) && td.MipLevels == 1 &&
					                       (td.BindFlags & D3D11_BIND_SHADER_RESOURCE);

					d3d11_bridge::twin twin;
					if(shareable)
					{
						twin = {t, open_shared(*dev, t, d)};
					}
					else
					{
						twin = bridge->take_twin(*dev, td.Width, td.Height);
					}

					ComPtr<ID3D11Texture2D> seen = twin.d3d11;
					texture_ptr made = own(std::move(twin.opened));
					if(!made) return nullptr;

					made->m_bridge = std::move(bridge);
					made->m_source = t;
					made->m_shared = std::move(seen);
					made->m_overwritten = overwritten;
					return made;
				}

				std::shared_ptr<d3d11_bridge> backend::bridge_to(ID3D11Device* d3d)
				{
					for(const auto& b : bridges)
						if(b->of(d3d)) return b;

					std::shared_ptr<d3d11_bridge> made = d3d11_bridge::make(*dev, d3d);
					if(!made) return nullptr;

					// a device's bridge goes when no texture uses it and others came
					if(bridges.size() >= 4) bridges.erase(bridges.begin());

					bridges.push_back(made);
					return made;
				}

				dg::texture* backend::use(gpu_texture* t, bool written)
				{
					if(!t) return nullptr;

					if(t->external())
					{
						if(!t->m_held)
						{
							if(t->m_shared != t->m_source && !t->m_overwritten) t->m_bridge->copy(t->m_shared.Get(), t->m_source.Get());

							t->m_bridge->to_gpu(*dev, t->get());
							t->m_held = true;
							held.push_back(t);
						}

						t->m_written = t->m_written || written;
					}

					return &t->get();
				}

				void backend::give_back()
				{
					for(gpu_texture* t : held)
					{
						t->m_bridge->to_d3d11(*dev, t->get());
						if(t->m_written && t->m_shared != t->m_source) t->m_bridge->copy(t->m_source.Get(), t->m_shared.Get());

						t->m_held = false;
						t->m_written = false;
					}

					held.clear();
				}

				void backend::worked(uint32_t draws, uint64_t bytes)
				{
					if(dev->kind() == dg::api::d3d11) return;

					m_draws += draws;
					m_bytes += bytes;
					if(m_draws < k_frame_draws / 2 && m_bytes < 32 * 1024 * 1024) return;

					submit();
				}

				void backend::submit()
				{
					if(dev->kind() == dg::api::d3d11) return;

					dev->next_frame();
					sent();
				}

				void backend::publish(dg::texture& t)
				{
					dev->publish(t);
					sent();
				}

				void backend::sent()
				{
					m_draws = 0;
					m_bytes = 0;

					static const bool log = std::getenv("YURBA_DRAW_LOG") != nullptr;
					if(log)
						for(const std::string& m : dev->debug_messages())
							std::fprintf(stderr, "draw %s: %s\n", dg::api_name(dev->kind()), m.c_str());

					if(dev->lost()) shared::get().device_lost(generation);
				}

				void backend::trim()
				{
					drop_spare();
					if(dev->kind() == dg::api::d3d11) return;

					for(const auto& b : bridges)
						b->drop_twins();

					// what was let go is freed when its frame comes round again
					for(uint32_t i = 0; i <= k_frames; ++i)
						submit();
				}

				backend::scope::scope(backend& b) : m_backend(b)
				{
					if(!b.context) return;

					b.context->SwapDeviceContextState(b.state.Get(), &m_before);
					b.dev->cmd().state_changed();
				}

				backend::scope::~scope()
				{
					m_backend.dev->cmd().set_targets({});
					m_backend.give_back();
					if(!m_backend.context) return;

					// the state keeps no textures
					m_backend.context->ClearState();
					m_backend.context->SwapDeviceContextState(m_before.Get(), nullptr);
				}
			} // namespace gpu_backend
		} // namespace draw
	} // namespace display
} // namespace yurba
