#include "internal.h"

#include <algorithm>
#include <cstring>

namespace yurba
{
	namespace display
	{
		namespace gpu
		{
			namespace d12
			{
				namespace
				{
					constexpr D3D12_RESOURCE_STATES k_sampled =
						D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;

					D3D12_HEAP_PROPERTIES heap(D3D12_HEAP_TYPE type)
					{
						D3D12_HEAP_PROPERTIES p{};
						p.Type = type;
						return p;
					}
				} // namespace

				void commands_impl::invalidate()
				{
					m_last_pso = nullptr;
					m_targets_dirty = true;
					m_viewport_dirty = true;
					m_last_scissor = {-1, -1, -1, -1};
					m_last_topology = D3D_PRIMITIVE_TOPOLOGY_UNDEFINED;
					m_views_valid = false;
				}

				void commands_impl::forget(const texture_impl* t)
				{
					for(unit& u : m_units)
						if(u.tex == t) u = {};

					bool used = m_targets.depth.tex == t;
					for(uint32_t i = 0; i < m_targets.count; ++i)
						used = used || m_targets.color[i].tex == t;

					if(used) m_targets = {};

					m_targets_dirty = true;
					m_views_valid = false;
				}

				void commands_impl::forget(const buffer_impl* b)
				{
					for(stream& s : m_streams)
						if(s.buffer == b) s = {};

					if(m_index == b) m_index = nullptr;
				}

				void commands_impl::forget(const shader* s)
				{
					if(m_pipeline && m_pipeline->desc().program == s) m_pipeline = nullptr;
				}

				void commands_impl::set_targets(const targets& t)
				{
					m_targets = t;
					m_targets_dirty = true;
				}

				void commands_impl::set_viewport(const viewport& v)
				{
					m_viewport = v;
					m_viewport_dirty = true;
				}

				void commands_impl::set_scissor(const RECT& r)
				{
					m_scissor = r;
				}

				void commands_impl::set_pipeline(const pipeline* p)
				{
					m_pipeline = static_cast<const pipeline_impl*>(p);
				}

				void commands_impl::set_vertex_buffer(uint32_t stream, const buffer* b, uint64_t offset)
				{
					if(stream < k_vertex_streams)
						m_streams[stream] = {const_cast<buffer_impl*>(static_cast<const buffer_impl*>(b)), offset};
				}

				void commands_impl::set_index_buffer(const buffer* b)
				{
					m_index = const_cast<buffer_impl*>(static_cast<const buffer_impl*>(b));
				}

				void commands_impl::set_constants(uint32_t slot, const void* data, size_t size)
				{
					if(slot >= k_constant_slots) return;

					constants& c = m_constants[slot];
					if(!data || size == 0)
					{
						c.bytes.clear();
						c.serial = 0;
						return;
					}

					size = std::min(size, k_max_constants); // a shader sees no more
					c.bytes.assign(static_cast<const uint8_t*>(data), static_cast<const uint8_t*>(data) + size);
					c.serial = 0;
					c.size = 0;
					constants_at(slot, 0);
				}

				// Where the slot's bytes are for this frame: copied into the ring when set, and again in each later frame. The
				// shader reads `wanted` bytes; a root view has no size, so what the bytes don't cover is zeros, as on Direct3D 11.
				D3D12_GPU_VIRTUAL_ADDRESS commands_impl::constants_at(uint32_t slot, size_t wanted)
				{
					constants& c = m_constants[slot];
					if(c.bytes.empty())
					{
						if(m_zero_serial != m_owner.serial() || !m_zero_cb)
						{
							const upload zero = m_owner.take(k_max_constants, 256);
							std::memset(zero.cpu, 0, k_max_constants);
							m_zero_cb = zero.gpu;
							m_zero_serial = m_owner.serial();
						}

						return m_zero_cb;
					}

					const size_t size = (std::max(c.bytes.size(), std::min(wanted, k_max_constants)) + 255) & ~static_cast<size_t>(255);
					if(c.serial != m_owner.serial() || !c.gpu || c.size < size)
					{
						const upload up = m_owner.take(size, 256);
						std::memcpy(up.cpu, c.bytes.data(), c.bytes.size());
						std::memset(up.cpu + c.bytes.size(), 0, size - c.bytes.size());

						c.gpu = up.gpu;
						c.size = size;
						c.serial = m_owner.serial();
					}

					return c.gpu;
				}

				void commands_impl::set_texture(uint32_t unit, const texture* t, const sampler* s)
				{
					if(unit >= k_texture_units) return;

					m_units[unit] = {const_cast<texture_impl*>(static_cast<const texture_impl*>(t)), static_cast<const sampler_impl*>(s)};
				}

				void commands_impl::apply_targets(bool read_only_depth)
				{
					std::array<D3D12_CPU_DESCRIPTOR_HANDLE, k_max_targets> rtv{};
					for(uint32_t i = 0; i < m_targets.count; ++i)
					{
						auto* t = static_cast<texture_impl*>(m_targets.color[i].tex);
						if(!t) continue;

						m_owner.transition(t->r, D3D12_RESOURCE_STATE_RENDER_TARGET);
						rtv[i] = t->rtv(m_targets.color[i].layer, m_targets.color[i].level);
					}

					auto* depth = static_cast<texture_impl*>(m_targets.depth.tex);
					const bool read_only = read_only_depth && depth && depth->dsv(true).ptr;
					if(depth)
						m_owner.transition(depth->r,
						                   read_only ? D3D12_RESOURCE_STATE_DEPTH_READ | k_sampled : D3D12_RESOURCE_STATE_DEPTH_WRITE);

					if(!m_targets_dirty && read_only == m_last_read_only) return;

					const D3D12_CPU_DESCRIPTOR_HANDLE dsv = depth ? depth->dsv(read_only) : D3D12_CPU_DESCRIPTOR_HANDLE{};
					m_owner.list()->OMSetRenderTargets(m_targets.count, rtv.data(), FALSE, depth ? &dsv : nullptr);

					m_targets_dirty = false;
					m_last_read_only = read_only;
				}

				D3D12_GPU_DESCRIPTOR_HANDLE commands_impl::view_table(const D3D12_CPU_DESCRIPTOR_HANDLE* views)
				{
					if(m_views_valid && std::memcmp(views, m_last_views, sizeof(m_last_views)) == 0) return m_last_view_table;

					uint32_t at = 0;
					m_owner.take_views(at);

					const D3D12_CPU_DESCRIPTOR_HANDLE dst = m_owner.view_heap_cpu(at);
					const UINT n = k_texture_units;
					m_owner.dev->CopyDescriptors(1, &dst, &n, k_texture_units, views, nullptr, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

					std::memcpy(m_last_views, views, sizeof(m_last_views));
					m_last_view_table = m_owner.view_heap_gpu(at);
					m_views_valid = true;
					return m_last_view_table;
				}

				bool commands_impl::prepare()
				{
					const pipeline_impl* p = m_pipeline;
					if(!p || !p->pso) return false;

					const auto* program = static_cast<const shader_impl*>(p->desc().program);
					if(!program) return false;

					m_owner.make_room();

					// What the shader samples. A texture that is also a target reads nothing; a depth that is only tested is
					// read through a read-only view.
					bool read_only = false;
					D3D12_CPU_DESCRIPTOR_HANDLE views[k_texture_units];
					for(uint32_t u = 0; u < k_texture_units; ++u)
						views[u] = m_owner.null_view(program->shapes[u]);

					texture_impl* sampled[k_texture_units] = {};
					int sampled_count = 0;

					const stage_bindings* stages[2] = {&program->desc().vertex, &program->desc().fragment};
					for(const stage_bindings* stage : stages)
						for(uint8_t t : stage->textures)
						{
							if(t >= k_texture_units) continue;

							texture_impl* tex = m_units[t].tex;
							if(!tex || !tex->srv.ptr) continue;

							bool use = true;
							if(tex == m_targets.depth.tex)
							{
								if(p->depth_writes || !tex->dsv(true).ptr)
									use = false;
								else
									read_only = true;
							}
							else
							{
								for(uint32_t i = 0; i < m_targets.count; ++i)
									if(tex == m_targets.color[i].tex) use = false;
							}

							if(!use) continue;

							views[t] = tex->srv;

							if(tex != m_targets.depth.tex) sampled[sampled_count++] = tex;
						}

					for(int i = 0; i < sampled_count; ++i)
						m_owner.transition(sampled[i]->r, sampled[i]->depth() ? D3D12_RESOURCE_STATE_DEPTH_READ | k_sampled : k_sampled);

					apply_targets(read_only);

					ID3D12GraphicsCommandList* list = m_owner.list();

					sampler_desc samplers[2][k_sampler_slots];
					int sampler_count[2] = {};

					for(int s = 0; s < 2; ++s)
					{
						const stage_bindings& stage = *stages[s];
						sampler_count[s] = static_cast<int>(std::min<size_t>(stage.sampler_units.size(), k_sampler_slots));

						for(int k = 0; k < sampler_count[s]; ++k)
						{
							const uint8_t u = stage.sampler_units[k];
							const sampler_impl* smp = u < k_texture_units && m_units[u].tex ? m_units[u].smp : nullptr;
							samplers[s][k] = smp ? smp->desc() : sampler_desc{};
						}
					}

					const D3D12_GPU_DESCRIPTOR_HANDLE vs_samplers = m_owner.sampler_table(samplers[0], sampler_count[0]);
					const D3D12_GPU_DESCRIPTOR_HANDLE ps_samplers = m_owner.sampler_table(samplers[1], sampler_count[1]);
					const D3D12_GPU_DESCRIPTOR_HANDLE views_at = view_table(views);

					if(p->pso.Get() != m_last_pso)
					{
						list->SetPipelineState(p->pso.Get());
						m_last_pso = p->pso.Get();
					}

					// every slot, as Direct3D 11 does: blocks the reflection doesn't list (b13) are read too
					size_t wanted[k_constant_slots] = {};
					for(const stage_bindings* stage : stages)
						for(size_t i = 0; i < stage->constants.size() && i < stage->constant_sizes.size(); ++i)
							if(stage->constants[i] < k_constant_slots)
								wanted[stage->constants[i]] = std::max<size_t>(wanted[stage->constants[i]], stage->constant_sizes[i]);

					for(uint32_t b = 0; b < k_constant_slots; ++b)
						list->SetGraphicsRootConstantBufferView(b, constants_at(b, wanted[b]));

					list->SetGraphicsRootDescriptorTable(k_constant_slots, views_at);
					list->SetGraphicsRootDescriptorTable(k_constant_slots + 1, vs_samplers);
					list->SetGraphicsRootDescriptorTable(k_constant_slots + 2, ps_samplers);

					if(m_viewport_dirty)
					{
						const D3D12_VIEWPORT vp{m_viewport.x,      m_viewport.y,         m_viewport.width,
						                        m_viewport.height, m_viewport.min_depth, m_viewport.max_depth};

						list->RSSetViewports(1, &vp);

						m_viewport_dirty = false;
					}

					// (Direct3D 12 always scissors: off is a rectangle as big as any target)
					const D3D12_RECT rect =
						p->desc().scissor ? D3D12_RECT{m_scissor.left, m_scissor.top, m_scissor.right, m_scissor.bottom}
										  : D3D12_RECT{0, 0, D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION, D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION};

					if(std::memcmp(&rect, &m_last_scissor, sizeof(rect)) != 0)
					{
						list->RSSetScissorRects(1, &rect);

						m_last_scissor = rect;
					}

					if(p->topology != m_last_topology)
					{
						list->IASetPrimitiveTopology(p->topology);

						m_last_topology = p->topology;
					}

					D3D12_VERTEX_BUFFER_VIEW vbv[k_vertex_streams + 1]{};
					UINT count = 0;

					for(const vertex_stream& s : p->desc().streams)
					{
						if(count >= k_vertex_streams) break;

						if(buffer_impl* b = m_streams[count].buffer; b && b->r.res)
						{
							m_owner.transition(b->r, D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER);

							const uint64_t offset = m_streams[count].offset;
							vbv[count] = {b->r.get()->GetGPUVirtualAddress() + offset,
							              static_cast<UINT>(b->r.get()->GetDesc().Width - offset), s.stride};
						}

						++count;
					}

					if(p->needs_zero)
					{
						// every vertex reads the same (0, 0, 0, 1)
						vbv[count] = {m_owner.zero_vertex(), 16, 0};

						++count;
					}

					if(count) list->IASetVertexBuffers(0, count, vbv);

					if(m_index && m_index->r.res)
					{
						m_owner.transition(m_index->r, D3D12_RESOURCE_STATE_INDEX_BUFFER);

						const D3D12_INDEX_BUFFER_VIEW ibv{m_index->r.get()->GetGPUVirtualAddress(),
						                                  static_cast<UINT>(m_index->r.get()->GetDesc().Width), DXGI_FORMAT_R32_UINT};

						list->IASetIndexBuffer(&ibv);
					}

					return true;
				}

				void commands_impl::draw(uint32_t vertex_count, uint32_t instance_count, uint32_t first_vertex, uint32_t first_instance)
				{
					if(vertex_count == 0 || instance_count == 0 || !prepare()) return;

					m_owner.list()->DrawInstanced(vertex_count, instance_count, first_vertex, first_instance);
				}

				void commands_impl::draw_indexed(uint32_t index_count, uint32_t instance_count, uint32_t first_index,
				                                 uint32_t first_instance)
				{
					if(index_count == 0 || instance_count == 0 || !m_index || !prepare()) return;

					m_owner.list()->DrawIndexedInstanced(index_count, instance_count, first_index, 0, first_instance);
				}

				void commands_impl::clear(const float color[4], float depth, const RECT* rect)
				{
					if(rect && (rect->right <= rect->left || rect->bottom <= rect->top)) return;

					apply_targets(false);

					const D3D12_RECT r = rect ? D3D12_RECT{rect->left, rect->top, rect->right, rect->bottom} : D3D12_RECT{};
					const UINT rects = rect ? 1u : 0u;
					ID3D12GraphicsCommandList* list = m_owner.list();

					for(uint32_t i = 0; i < m_targets.count; ++i)
						if(auto* t = static_cast<texture_impl*>(m_targets.color[i].tex))
							list->ClearRenderTargetView(t->rtv(m_targets.color[i].layer, m_targets.color[i].level), color, rects,
							                            rect ? &r : nullptr);

					if(auto* d = static_cast<texture_impl*>(m_targets.depth.tex))
						list->ClearDepthStencilView(d->dsv(false), D3D12_CLEAR_FLAG_DEPTH, depth, 0, rects, rect ? &r : nullptr);
				}

				void commands_impl::write_buffer(buffer& b, uint64_t offset, const void* data, size_t size)
				{
					auto& impl = static_cast<buffer_impl&>(b);
					if(!impl.r.res || !data || size == 0 || offset + size > impl.desc().size) return;

					const upload up = m_owner.take(size, 16);
					if(!up.buffer) return;

					std::memcpy(up.cpu, data, size);

					m_owner.transition(impl.r, D3D12_RESOURCE_STATE_COPY_DEST);
					m_owner.list()->CopyBufferRegion(impl.r.get(), offset, up.buffer, up.offset, size);
				}

				void commands_impl::write_texture(texture& t, uint32_t layer, uint32_t level, const box& region, const void* data,
				                                  uint32_t row_bytes)
				{
					auto& impl = static_cast<texture_impl&>(t);
					if(!data || !impl.r.res || region.width == 0 || region.height == 0 || region.depth == 0) return;

					const texture_desc& d = impl.desc();
					const uint32_t bytes = region.width * format_bytes(d.fmt);
					const uint32_t pitch = (bytes + D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1) & ~(D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1);

					const upload up =
						m_owner.take(static_cast<uint64_t>(pitch) * region.height * region.depth, D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT);
					if(!up.buffer) return;

					const auto* src = static_cast<const uint8_t*>(data);
					for(uint32_t row = 0; row < region.height * region.depth; ++row)
						std::memcpy(up.cpu + static_cast<size_t>(row) * pitch, src + static_cast<size_t>(row) * row_bytes, bytes);

					D3D12_TEXTURE_COPY_LOCATION dst{};
					dst.pResource = impl.r.get();
					dst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
					dst.SubresourceIndex = level + (d.kind == texture_kind::tex3d ? 0 : layer) * d.levels;

					D3D12_TEXTURE_COPY_LOCATION from{};
					from.pResource = up.buffer;
					from.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
					from.PlacedFootprint.Offset = up.offset;
					from.PlacedFootprint.Footprint = {dxgi_format(d.fmt), region.width, region.height, region.depth, pitch};

					m_owner.transition(impl.r, D3D12_RESOURCE_STATE_COPY_DEST);
					m_owner.list()->CopyTextureRegion(&dst, region.x, region.y, region.z, &from, nullptr);
				}

				void commands_impl::copy_texture(texture& dst, uint32_t x, uint32_t y, texture& src, const box& region)
				{
					auto& to = static_cast<texture_impl&>(dst);
					auto& from = static_cast<texture_impl&>(src);
					m_owner.transition(from.r, D3D12_RESOURCE_STATE_COPY_SOURCE);
					m_owner.transition(to.r, D3D12_RESOURCE_STATE_COPY_DEST);

					D3D12_TEXTURE_COPY_LOCATION d{};
					d.pResource = to.r.get();
					d.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;

					D3D12_TEXTURE_COPY_LOCATION s{};
					s.pResource = from.r.get();
					s.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;

					const D3D12_BOX b{region.x, region.y, 0, region.x + region.width, region.y + region.height, 1};
					m_owner.list()->CopyTextureRegion(&d, x, y, 0, &s, &b);
				}

				void commands_impl::copy_texture(readback& dst, uint32_t x, uint32_t y, texture& src, const box& region)
				{
					auto& to = static_cast<readback_impl&>(dst);
					auto& from = static_cast<texture_impl&>(src);
					m_owner.transition(from.r, D3D12_RESOURCE_STATE_COPY_SOURCE);

					D3D12_TEXTURE_COPY_LOCATION d{};
					d.pResource = to.buffer.Get();
					d.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
					d.PlacedFootprint.Footprint = {dxgi_format(to.desc().fmt), to.desc().width, to.desc().height, 1, to.pitch};

					D3D12_TEXTURE_COPY_LOCATION s{};
					s.pResource = from.r.get();
					s.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;

					const D3D12_BOX b{region.x, region.y, 0, region.x + region.width, region.y + region.height, 1};
					m_owner.list()->CopyTextureRegion(&d, x, y, 0, &s, &b);
					to.serial = m_owner.serial();
				}

				void commands_impl::resolve(texture& dst, texture& src)
				{
					auto& to = static_cast<texture_impl&>(dst);
					auto& from = static_cast<texture_impl&>(src);

					ID3D12GraphicsCommandList* list = m_owner.list();
					if(!from.depth())
					{
						m_owner.transition(from.r, D3D12_RESOURCE_STATE_RESOLVE_SOURCE);
						m_owner.transition(to.r, D3D12_RESOURCE_STATE_RESOLVE_DEST);

						list->ResolveSubresource(to.r.get(), 0, from.r.get(), 0, dxgi_format(src.desc().fmt));
						return;
					}

					// no depth resolve: a pass writes sample 0
					if(!from.srv.ptr || !m_owner.depth_resolve_pso) return;

					m_owner.make_room();

					m_owner.transition(from.r, D3D12_RESOURCE_STATE_DEPTH_READ | k_sampled);
					m_owner.transition(to.r, D3D12_RESOURCE_STATE_DEPTH_WRITE);

					const D3D12_CPU_DESCRIPTOR_HANDLE dsv = to.dsv(false);
					list->OMSetRenderTargets(0, nullptr, FALSE, &dsv);

					const D3D12_VIEWPORT vp{0.0f, 0.0f, static_cast<float>(dst.desc().width), static_cast<float>(dst.desc().height),
					                        0.0f, 1.0f};
					const D3D12_RECT all{0, 0, static_cast<LONG>(dst.desc().width), static_cast<LONG>(dst.desc().height)};
					list->RSSetViewports(1, &vp);
					list->RSSetScissorRects(1, &all);

					m_owner.draw_fullscreen(m_owner.depth_resolve_pso.Get(), from.srv);
				}

				bool commands_impl::read_texture(texture& t, uint32_t layer, const box& region, void* out)
				{
					auto& impl = static_cast<texture_impl&>(t);
					const texture_desc& d = impl.desc();
					if(!out || !impl.r.res || region.width == 0 || region.height == 0 || region.x + region.width > d.width ||
					   region.y + region.height > d.height)
						return false;

					// a depth is copied whole
					const bool whole = impl.depth();

					const uint32_t w = whole ? d.width : region.width;
					const uint32_t h = whole ? d.height : region.height;
					const uint32_t pixel = format_bytes(d.fmt);
					const uint32_t pitch = (w * pixel + D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1) & ~(D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1);
					const uint64_t size = static_cast<uint64_t>(pitch) * h;

					D3D12_RESOURCE_DESC bd{};
					bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
					bd.Width = size;
					bd.Height = 1;
					bd.DepthOrArraySize = 1;
					bd.MipLevels = 1;
					bd.SampleDesc.Count = 1;
					bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

					const D3D12_HEAP_PROPERTIES hp = heap(D3D12_HEAP_TYPE_READBACK);
					ComPtr<ID3D12Resource> readback;
					if(FAILED(m_owner.dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
					                                               IID_PPV_ARGS(&readback))))
						return false;

					m_owner.transition(impl.r, D3D12_RESOURCE_STATE_COPY_SOURCE);

					D3D12_TEXTURE_COPY_LOCATION dst{};
					dst.pResource = readback.Get();
					dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
					dst.PlacedFootprint.Footprint = {impl.depth() ? DXGI_FORMAT_R32_TYPELESS : dxgi_format(d.fmt), w, h, 1, pitch};
					if(impl.depth() && !(d.usage & texture_sampled)) dst.PlacedFootprint.Footprint.Format = DXGI_FORMAT_D32_FLOAT;

					D3D12_TEXTURE_COPY_LOCATION src{};
					src.pResource = impl.r.get();
					src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
					src.SubresourceIndex = layer * d.levels;
					const D3D12_BOX b{region.x, region.y, 0, region.x + region.width, region.y + region.height, 1};

					m_owner.list()->CopyTextureRegion(&dst, 0, 0, 0, &src, whole ? nullptr : &b);

					m_owner.flush();

					const D3D12_RANGE range{0, static_cast<SIZE_T>(size)};
					void* mapped = nullptr;
					if(FAILED(readback->Map(0, &range, &mapped))) return false;

					const size_t row = static_cast<size_t>(region.width) * pixel;
					const auto* from = static_cast<const uint8_t*>(mapped);
					if(whole) from += region.y * static_cast<size_t>(pitch) + region.x * pixel;

					for(uint32_t y = 0; y < region.height; ++y)
						std::memcpy(static_cast<uint8_t*>(out) + y * row, from + y * static_cast<size_t>(pitch), row);

					const D3D12_RANGE none{0, 0};
					readback->Unmap(0, &none);
					return true;
				}

				void commands_impl::timer_begin(int id)
				{
					device_impl& o = m_owner;
					if(!o.timers_on || id < 0 || id >= device_impl::k_timers || !o.timestamps()) return;

					o.list()->EndQuery(o.timestamps(), D3D12_QUERY_TYPE_TIMESTAMP, device_impl::timer_query(id, o.timer_ring, 0));
				}

				void commands_impl::timer_end(int id)
				{
					device_impl& o = m_owner;
					if(!o.timers_on || id < 0 || id >= device_impl::k_timers || !o.timestamps()) return;

					o.list()->EndQuery(o.timestamps(), D3D12_QUERY_TYPE_TIMESTAMP, device_impl::timer_query(id, o.timer_ring, 1));
					o.timer_used[id][o.timer_ring] = true;
				}
			} // namespace d12
		} // namespace gpu
	} // namespace display
} // namespace yurba
