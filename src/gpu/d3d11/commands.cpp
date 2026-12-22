#include "internal.h"

#include <algorithm>
#include <cstring>

namespace yurba
{
	namespace display
	{
		namespace gpu
		{
			namespace d11
			{
				commands_impl::commands_impl(device_impl& owner) : m_owner(owner), m_ctx(owner.ctx())
				{
				}

				void commands_impl::invalidate()
				{
					m_last_pipeline = nullptr;
					m_last_rs = nullptr;
					m_last_ds = nullptr;
					m_last_bs = nullptr;
					m_last_vs = nullptr;
					m_last_ps = nullptr;
					m_last_layout = nullptr;
					m_last_topology = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
					m_last_rtv = {};
					m_last_rtv_count = -1;
					m_last_dsv = nullptr;
					m_viewport_dirty = true;
					m_scissor_dirty = true;
				}

				void commands_impl::forget(const texture_impl* t)
				{
					for(unit& u : m_units)
						if(u.tex == t) u = {};

					bool used = m_targets.depth.tex == t;
					for(uint32_t i = 0; i < m_targets.count; ++i)
						used = used || m_targets.color[i].tex == t;

					if(used)
					{
						m_targets = {};
						m_ctx->OMSetRenderTargets(0, nullptr, nullptr);
						invalidate();
					}
				}

				void commands_impl::forget(const buffer_impl* b)
				{
					for(stream& s : m_streams)
						if(s.buffer == b->get()) s = {};

					if(m_index == b->get()) m_index = nullptr;
				}

				void commands_impl::forget(const shader* s)
				{
					if(m_pipeline && m_pipeline->desc().program == s) m_pipeline = nullptr;
				}

				void commands_impl::set_targets(const targets& t)
				{
					m_targets = t;
				}

				void commands_impl::set_viewport(const viewport& v)
				{
					m_viewport = v;
					m_viewport_dirty = true;
				}

				void commands_impl::set_scissor(const RECT& r)
				{
					if(std::memcmp(&r, &m_scissor, sizeof(RECT)) == 0) return;

					m_scissor = r;
					m_scissor_dirty = true;
				}

				void commands_impl::set_pipeline(const pipeline* p)
				{
					m_pipeline = static_cast<const pipeline_impl*>(p);
				}

				void commands_impl::set_vertex_buffer(uint32_t stream, const buffer* b, uint64_t offset)
				{
					if(stream >= k_vertex_streams) return;

					m_streams[stream] = {b ? static_cast<const buffer_impl*>(b)->get() : nullptr, static_cast<UINT>(offset)};
				}

				void commands_impl::set_index_buffer(const buffer* b)
				{
					m_index = b ? static_cast<const buffer_impl*>(b)->get() : nullptr;
				}

				void commands_impl::set_constants(uint32_t slot, const void* data, size_t size)
				{
					if(slot >= k_constant_slots) return;

					if(!data || size == 0)
					{
						m_constants[slot] = nullptr;
						return;
					}

					// constant buffers come in 16-byte rows
					const uint32_t bytes = static_cast<uint32_t>((size + 15) & ~static_cast<size_t>(15));
					ComPtr<ID3D11Buffer>& b = m_constant_buffers[slot][bytes];
					if(!b)
					{
						D3D11_BUFFER_DESC d{};
						d.ByteWidth = bytes;
						d.Usage = D3D11_USAGE_DYNAMIC;
						d.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
						d.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
						if(FAILED(m_owner.dev()->CreateBuffer(&d, nullptr, &b))) return;
					}

					D3D11_MAPPED_SUBRESOURCE mapped{};
					if(SUCCEEDED(m_ctx->Map(b.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
					{
						std::memcpy(mapped.pData, data, size);
						if(bytes > size) std::memset(static_cast<uint8_t*>(mapped.pData) + size, 0, bytes - size);

						m_ctx->Unmap(b.Get(), 0);
					}

					m_constants[slot] = b.Get();
				}

				void commands_impl::set_texture(uint32_t unit, const texture* t, const sampler* s)
				{
					if(unit >= k_texture_units) return;

					m_units[unit] = {const_cast<texture_impl*>(static_cast<const texture_impl*>(t)), static_cast<const sampler_impl*>(s)};
				}

				void commands_impl::apply_targets(bool read_only_depth)
				{
					std::array<ID3D11RenderTargetView*, k_max_targets> rtv{};
					for(uint32_t i = 0; i < m_targets.count; ++i)
					{
						const target_view& v = m_targets.color[i];
						rtv[i] = v.tex ? static_cast<texture_impl*>(v.tex)->rtv(v.layer, v.level) : nullptr;
					}

					auto* depth = static_cast<texture_impl*>(m_targets.depth.tex);
					ID3D11DepthStencilView* dsv = nullptr;
					if(depth)
					{
						dsv = read_only_depth ? depth->dsv(true) : nullptr;
						if(!dsv) dsv = depth->dsv(false);
					}

					const int count = static_cast<int>(m_targets.count);
					if(m_last_rtv_count == count && m_last_rtv == rtv && m_last_dsv == dsv) return;

					// the textures of the last draw off first: one may be a target now
					ID3D11ShaderResourceView* none[k_texture_units] = {};
					m_ctx->VSSetShaderResources(0, k_texture_units, none);
					m_ctx->PSSetShaderResources(0, k_texture_units, none);

					m_ctx->OMSetRenderTargets(static_cast<UINT>(count), rtv.data(), dsv);

					m_last_rtv = rtv;
					m_last_rtv_count = count;
					m_last_dsv = dsv;
				}

				bool commands_impl::prepare()
				{
					const pipeline_impl* p = m_pipeline;
					if(!p) return false;

					const auto* program = static_cast<const shader_impl*>(p->desc().program);
					if(!program) return false;

					// What each stage samples. A texture that is also a target reads nothing; a depth that is only tested is read
					// through a read-only view.
					bool read_only = false;
					ID3D11ShaderResourceView* srvs[2][k_texture_units] = {};
					UINT srv_count[2] = {};

					const stage_bindings* stages[2] = {&program->desc().vertex, &program->desc().fragment};
					for(int s = 0; s < 2; ++s)
						for(uint8_t t : stages[s]->textures)
						{
							if(t >= k_texture_units) continue;

							texture_impl* tex = m_units[t].tex;
							ID3D11ShaderResourceView* v = tex ? tex->srv() : nullptr;
							if(v)
							{
								if(tex == m_targets.depth.tex)
								{
									if(p->depth_writes || !tex->dsv(true))
										v = nullptr;
									else
										read_only = true;
								}
								else
								{
									for(uint32_t i = 0; i < m_targets.count; ++i)
										if(tex == m_targets.color[i].tex) v = nullptr;
								}
							}

							srvs[s][t] = v;
							srv_count[s] = std::max<UINT>(srv_count[s], t + 1u);
						}

					apply_targets(read_only);

					const sampler* fallback = nullptr;
					for(int s = 0; s < 2; ++s)
					{
						const stage_bindings& stage = *stages[s];
						ID3D11SamplerState* samplers[k_sampler_slots] = {};
						const UINT sampler_count = static_cast<UINT>(std::min<size_t>(stage.sampler_units.size(), k_sampler_slots));
						for(UINT k = 0; k < sampler_count; ++k)
						{
							const uint8_t u = stage.sampler_units[k];
							const sampler_impl* state = u < k_texture_units ? m_units[u].smp : nullptr;
							if(!state)
							{
								if(!fallback) fallback = m_owner.get_sampler(sampler_desc{});
								state = static_cast<const sampler_impl*>(fallback);
							}

							samplers[k] = state->get();
						}

						if(s == 0)
						{
							m_ctx->VSSetConstantBuffers(0, k_constant_slots, m_constants);
							if(srv_count[0]) m_ctx->VSSetShaderResources(0, srv_count[0], srvs[0]);
							if(sampler_count) m_ctx->VSSetSamplers(0, sampler_count, samplers);
						}
						else
						{
							UINT block_count = 0;
							for(uint8_t b : stage.constants)
								block_count = std::max<UINT>(block_count, b + 1u);

							if(block_count) m_ctx->PSSetConstantBuffers(0, block_count, m_constants);
							if(srv_count[1]) m_ctx->PSSetShaderResources(0, srv_count[1], srvs[1]);
							if(sampler_count) m_ctx->PSSetSamplers(0, sampler_count, samplers);
						}
					}

					if(p != m_last_pipeline)
					{
						if(p->rasterizer.Get() != m_last_rs)
						{
							m_ctx->RSSetState(p->rasterizer.Get());
							m_last_rs = p->rasterizer.Get();
						}

						if(p->depth.Get() != m_last_ds)
						{
							m_ctx->OMSetDepthStencilState(p->depth.Get(), 0);
							m_last_ds = p->depth.Get();
						}

						if(p->blend.Get() != m_last_bs)
						{
							m_ctx->OMSetBlendState(p->blend.Get(), nullptr, 0xFFFFFFFF);
							m_last_bs = p->blend.Get();
						}

						if(program->vs() != m_last_vs)
						{
							m_ctx->VSSetShader(program->vs(), nullptr, 0);
							m_last_vs = program->vs();
						}

						if(program->ps() != m_last_ps)
						{
							m_ctx->PSSetShader(program->ps(), nullptr, 0);
							m_last_ps = program->ps();
						}

						if(p->layout.Get() != m_last_layout)
						{
							m_ctx->IASetInputLayout(p->layout.Get());
							m_last_layout = p->layout.Get();
						}

						if(p->topology != m_last_topology)
						{
							m_ctx->IASetPrimitiveTopology(p->topology);
							m_last_topology = p->topology;
						}

						m_last_pipeline = p;
					}

					if(m_viewport_dirty)
					{
						const D3D11_VIEWPORT vp{m_viewport.x,      m_viewport.y,         m_viewport.width,
						                        m_viewport.height, m_viewport.min_depth, m_viewport.max_depth};
						m_ctx->RSSetViewports(1, &vp);

						m_viewport_dirty = false;
					}

					if(p->desc().scissor && m_scissor_dirty)
					{
						m_ctx->RSSetScissorRects(1, &m_scissor);

						m_scissor_dirty = false;
					}

					ID3D11Buffer* buffers[k_vertex_streams + 1] = {};
					UINT strides[k_vertex_streams + 1] = {};
					UINT offsets[k_vertex_streams + 1] = {};
					UINT count = 0;

					for(const vertex_stream& s : p->desc().streams)
					{
						if(count >= k_vertex_streams) break;

						buffers[count] = m_streams[count].buffer;
						strides[count] = s.stride;
						offsets[count] = m_streams[count].offset;

						++count;
					}

					if(p->needs_zero)
					{
						buffers[count] = m_owner.zero_vb.Get();
						strides[count] = 0; // every vertex reads the same (0, 0, 0, 1)
						++count;
					}

					if(count) m_ctx->IASetVertexBuffers(0, count, buffers, strides, offsets);

					if(m_index) m_ctx->IASetIndexBuffer(m_index, DXGI_FORMAT_R32_UINT, 0);

					return true;
				}

				void commands_impl::draw(uint32_t vertex_count, uint32_t instance_count, uint32_t first_vertex, uint32_t first_instance)
				{
					if(vertex_count == 0 || instance_count == 0 || !prepare()) return;

					if(instance_count == 1 && first_instance == 0)
						m_ctx->Draw(vertex_count, first_vertex);
					else
						m_ctx->DrawInstanced(vertex_count, instance_count, first_vertex, first_instance);
				}

				void commands_impl::draw_indexed(uint32_t index_count, uint32_t instance_count, uint32_t first_index,
				                                 uint32_t first_instance)
				{
					if(index_count == 0 || instance_count == 0 || !m_index || !prepare()) return;

					if(instance_count == 1 && first_instance == 0)
						m_ctx->DrawIndexed(index_count, first_index, 0);
					else
						m_ctx->DrawIndexedInstanced(index_count, instance_count, first_index, 0, first_instance);
				}

				void commands_impl::clear(const float color[4], float depth, const RECT* rect)
				{
					if(rect)
					{
						clear_scissored(color, depth, *rect);
						return;
					}

					apply_targets(false);

					for(uint32_t i = 0; i < m_targets.count; ++i)
						if(m_last_rtv[i]) m_ctx->ClearRenderTargetView(m_last_rtv[i], color);

					if(m_last_dsv) m_ctx->ClearDepthStencilView(m_last_dsv, D3D11_CLEAR_DEPTH, depth, 0);
				}

				void commands_impl::clear_scissored(const float color[4], float depth, const RECT& rect)
				{
					if(!m_owner.fullscreen_vs || !m_owner.clear_ps) return;

					const float constants[8] = {color[0], color[1], color[2], color[3], depth, 0.0f, 0.0f, 0.0f};
					m_ctx->UpdateSubresource(m_owner.clear_cb.Get(), 0, nullptr, constants, 0, 0);

					apply_targets(false);

					uint32_t width = 0;
					uint32_t height = 0;
					const texture* any = m_targets.count ? m_targets.color[0].tex : m_targets.depth.tex;
					if(any)
					{
						width = any->desc().width;
						height = any->desc().height;
					}

					const D3D11_VIEWPORT full{0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height), 0.0f, 1.0f};
					m_ctx->RSSetViewports(1, &full);
					m_ctx->RSSetScissorRects(1, &rect);

					m_ctx->RSSetState(m_owner.scissor_rs.Get());
					m_ctx->OMSetDepthStencilState(m_owner.always_ds.Get(), 0);
					m_ctx->OMSetBlendState(m_owner.opaque_bs.Get(), nullptr, 0xFFFFFFFF);

					m_ctx->IASetInputLayout(nullptr);
					m_ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

					m_ctx->VSSetShader(m_owner.fullscreen_vs.Get(), nullptr, 0);
					m_ctx->PSSetShader(m_owner.clear_ps.Get(), nullptr, 0);

					ID3D11Buffer* cb = m_owner.clear_cb.Get();
					m_ctx->PSSetConstantBuffers(0, 1, &cb);

					m_ctx->Draw(3, 0);

					invalidate();
					m_last_rtv_count = -1;
				}

				void commands_impl::write_buffer(buffer& b, uint64_t offset, const void* data, size_t size)
				{
					auto& impl = static_cast<buffer_impl&>(b);
					if(!data || size == 0 || offset + size > impl.desc().size) return;

					const D3D11_BOX box{static_cast<UINT>(offset), 0, 0, static_cast<UINT>(offset + size), 1, 1};
					m_ctx->UpdateSubresource(impl.get(), 0, &box, data, 0, 0);
				}

				void commands_impl::write_texture(texture& t, uint32_t layer, uint32_t level, const box& region, const void* data,
				                                  uint32_t row_bytes)
				{
					auto& impl = static_cast<texture_impl&>(t);
					if(!data || !impl.resource()) return;

					const texture_desc& d = impl.desc();
					const UINT sub = D3D11CalcSubresource(level, d.kind == texture_kind::tex3d ? 0 : layer, d.levels);
					const D3D11_BOX b{
						region.x, region.y, region.z, region.x + region.width, region.y + region.height, region.z + region.depth};
					m_ctx->UpdateSubresource(impl.resource(), sub, &b, data, row_bytes, row_bytes * region.height);
				}

				void commands_impl::copy_texture(texture& dst, uint32_t x, uint32_t y, texture& src, const box& region)
				{
					const D3D11_BOX b{region.x, region.y, 0, region.x + region.width, region.y + region.height, 1};
					m_ctx->CopySubresourceRegion(static_cast<texture_impl&>(dst).resource(), 0, x, y, 0,
					                             static_cast<texture_impl&>(src).resource(), 0, &b);
				}

				void commands_impl::copy_texture(readback& dst, uint32_t x, uint32_t y, texture& src, const box& region)
				{
					const D3D11_BOX b{region.x, region.y, 0, region.x + region.width, region.y + region.height, 1};
					m_ctx->CopySubresourceRegion(static_cast<readback_impl&>(dst).get(), 0, x, y, 0,
					                             static_cast<texture_impl&>(src).resource(), 0, &b);
				}

				void commands_impl::generate_mips(texture& t)
				{
					auto& impl = static_cast<texture_impl&>(t);
					if(impl.desc().levels > 1 && impl.srv()) m_ctx->GenerateMips(impl.srv());
				}

				void commands_impl::resolve(texture& dst, texture& src)
				{
					auto& to = static_cast<texture_impl&>(dst);
					auto& from = static_cast<texture_impl&>(src);
					if(!(src.desc().usage & texture_depth))
					{
						m_ctx->ResolveSubresource(to.resource(), 0, from.resource(), 0, dxgi_format(src.desc().fmt));
						return;
					}

					// Direct3D 11 resolves no depth: a pass writes sample 0
					ID3D11ShaderResourceView* srv = from.srv();
					ID3D11DepthStencilView* dsv = to.dsv(false);
					if(!srv || !dsv || !m_owner.depth_resolve_ps) return;

					ID3D11ShaderResourceView* none[k_texture_units] = {};
					m_ctx->VSSetShaderResources(0, k_texture_units, none);
					m_ctx->PSSetShaderResources(0, k_texture_units, none);

					m_ctx->OMSetRenderTargets(0, nullptr, dsv);

					const D3D11_VIEWPORT vp{0.0f, 0.0f, static_cast<float>(dst.desc().width), static_cast<float>(dst.desc().height),
					                        0.0f, 1.0f};
					m_ctx->RSSetViewports(1, &vp);
					m_ctx->RSSetState(m_owner.plain_rs.Get());
					m_ctx->OMSetDepthStencilState(m_owner.always_ds.Get(), 0);

					m_ctx->IASetInputLayout(nullptr);
					m_ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

					m_ctx->VSSetShader(m_owner.fullscreen_vs.Get(), nullptr, 0);
					m_ctx->PSSetShader(m_owner.depth_resolve_ps.Get(), nullptr, 0);
					m_ctx->PSSetShaderResources(0, 1, &srv);

					m_ctx->Draw(3, 0);

					m_ctx->PSSetShaderResources(0, 1, none);
					invalidate();
				}

				bool commands_impl::read_texture(texture& t, uint32_t layer, const box& region, void* out)
				{
					auto& impl = static_cast<texture_impl&>(t);
					const texture_desc& d = impl.desc();
					if(!out || region.width == 0 || region.height == 0 || region.x + region.width > d.width ||
					   region.y + region.height > d.height)
						return false;

					const uint32_t pixel = format_bytes(d.fmt);

					// a depth is copied whole
					const bool whole = d.fmt == format::d32_float;

					D3D11_TEXTURE2D_DESC sd{};
					sd.Width = whole ? d.width : region.width;
					sd.Height = whole ? d.height : region.height;
					sd.MipLevels = 1;
					sd.ArraySize = 1;
					sd.Format = d.fmt == format::d32_float ? DXGI_FORMAT_R32_TYPELESS : dxgi_format(d.fmt);
					sd.SampleDesc.Count = 1;
					sd.Usage = D3D11_USAGE_STAGING;
					sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;

					ComPtr<ID3D11Texture2D> staging;
					if(FAILED(m_owner.dev()->CreateTexture2D(&sd, nullptr, &staging))) return false;

					const D3D11_BOX b{region.x, region.y, 0, region.x + region.width, region.y + region.height, 1};
					m_ctx->CopySubresourceRegion(staging.Get(), 0, 0, 0, 0, impl.resource(), D3D11CalcSubresource(0, layer, d.levels),
					                             whole ? nullptr : &b);

					D3D11_MAPPED_SUBRESOURCE mapped{};
					if(FAILED(m_ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped))) return false;

					const size_t row = static_cast<size_t>(region.width) * pixel;
					const auto* from = static_cast<const uint8_t*>(mapped.pData);
					if(whole) from += region.y * mapped.RowPitch + region.x * pixel;

					for(uint32_t y = 0; y < region.height; ++y)
						std::memcpy(static_cast<uint8_t*>(out) + y * row, from + y * mapped.RowPitch, row);

					m_ctx->Unmap(staging.Get(), 0);
					return true;
				}

				void commands_impl::timer_begin(int id)
				{
					device_impl& o = m_owner;
					if(!o.timers_on || id < 0 || id >= device_impl::k_timers) return;

					auto& q = o.timer_queries[id][o.timer_ring];
					for(int k = 0; k < 2; ++k)
						if(!q[k])
						{
							const D3D11_QUERY_DESC qd{D3D11_QUERY_TIMESTAMP, 0};
							o.dev()->CreateQuery(&qd, &q[k]);
						}

					if(q[0]) m_ctx->End(q[0].Get());
				}

				void commands_impl::timer_end(int id)
				{
					device_impl& o = m_owner;
					if(!o.timers_on || id < 0 || id >= device_impl::k_timers) return;

					auto& q = o.timer_queries[id][o.timer_ring];
					if(!q[0] || !q[1]) return;

					m_ctx->End(q[1].Get());
					o.timer_used[id][o.timer_ring] = true;
				}
			} // namespace d11
		} // namespace gpu
	} // namespace display
} // namespace yurba
