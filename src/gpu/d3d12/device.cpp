#include "internal.h"

#include <d3dcompiler.h>

#include <algorithm>
#include <cstring>
#include <format>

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

					const char* k_fullscreen_vs = R"(
struct O { float4 pos : SV_Position; float2 uv : TEXCOORD0; };
O main(uint id : SV_VertexID) {
    O o;
    float2 t = float2((id << 1) & 2, id & 2);
    o.uv = t;
    o.pos = float4(t * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
    return o;
}
)";
					const char* k_depth_resolve_ps = R"(
Texture2DMS<float> depth : register(t0);
float main(float4 pos : SV_Position) : SV_Depth {
    return depth.Load(int2(pos.xy), 0);
}
)";
					const char* k_copy_ps = R"(
Texture2D frame : register(t0);
float4 main(float4 pos : SV_Position) : SV_Target {
    return frame.Load(int3(int(pos.x), int(pos.y), 0));
}
)";
					const char* k_copy_flip_ps = R"(
Texture2D frame : register(t0);
float4 main(float4 pos : SV_Position) : SV_Target {
    uint w, h;
    frame.GetDimensions(w, h);
    return frame.Load(int3(int(pos.x), int(h) - 1 - int(pos.y), 0));
}
)";

					uint64_t align_up(uint64_t v, uint64_t a)
					{
						return (v + a - 1) & ~(a - 1);
					}

					D3D12_HEAP_PROPERTIES heap(D3D12_HEAP_TYPE type)
					{
						D3D12_HEAP_PROPERTIES p{};
						p.Type = type;
						return p;
					}

					D3D12_RESOURCE_DESC raw_buffer(uint64_t size)
					{
						D3D12_RESOURCE_DESC d{};
						d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
						d.Width = size;
						d.Height = 1;
						d.DepthOrArraySize = 1;
						d.MipLevels = 1;
						d.SampleDesc.Count = 1;
						d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
						return d;
					}

					D3D12_BLEND blend_of(blend_factor f)
					{
						switch(f)
						{
						case blend_factor::zero:
							return D3D12_BLEND_ZERO;
						case blend_factor::src_alpha:
							return D3D12_BLEND_SRC_ALPHA;
						case blend_factor::inv_src_alpha:
							return D3D12_BLEND_INV_SRC_ALPHA;
						case blend_factor::inv_src1_color:
							return D3D12_BLEND_INV_SRC1_COLOR;
						case blend_factor::inv_src1_alpha:
							return D3D12_BLEND_INV_SRC1_ALPHA;
						default:
							return D3D12_BLEND_ONE;
						}
					}

					D3D12_COMPARISON_FUNC compare_of(compare c)
					{
						switch(c)
						{
						case compare::never:
							return D3D12_COMPARISON_FUNC_NEVER;
						case compare::greater:
							return D3D12_COMPARISON_FUNC_GREATER;
						case compare::always:
							return D3D12_COMPARISON_FUNC_ALWAYS;
						default:
							return D3D12_COMPARISON_FUNC_LESS;
						}
					}

					void write_sampler(ID3D12Device* dev, D3D12_CPU_DESCRIPTOR_HANDLE at, const sampler_desc& s)
					{
						D3D12_SAMPLER_DESC d{};
						const bool all_linear = s.min == filter::linear && s.mag == filter::linear && s.mip == filter::linear;
						if(s.anisotropy > 1 && s.mipmapped && all_linear)
						{
							d.Filter = D3D12_FILTER_ANISOTROPIC;
							d.MaxAnisotropy = s.anisotropy;
						}
						else
						{
							const auto type = [](filter f)
							{
								return f == filter::linear ? D3D12_FILTER_TYPE_LINEAR : D3D12_FILTER_TYPE_POINT;
							};
							d.Filter =
								D3D12_ENCODE_BASIC_FILTER(type(s.min), type(s.mag), type(s.mip), D3D12_FILTER_REDUCTION_TYPE_STANDARD);
							d.MaxAnisotropy = 1;
						}

						const auto mode = [](address a)
						{
							return a == address::wrap ? D3D12_TEXTURE_ADDRESS_MODE_WRAP : D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
						};
						d.AddressU = mode(s.u);
						d.AddressV = mode(s.v);
						d.AddressW = mode(s.w);
						d.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
						d.MinLOD = 0.0f;
						d.MaxLOD = s.mipmapped ? D3D12_FLOAT32_MAX : 0.0f;
						dev->CreateSampler(&d, at);
					}
				} // namespace

				std::vector<uint8_t> compile_hlsl(const char* source, const char* target)
				{
					ComPtr<ID3DBlob> code;
					ComPtr<ID3DBlob> errors;
					if(FAILED(D3DCompile(source, std::strlen(source), nullptr, nullptr, nullptr, "main", target,
					                     D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors)))
						return {};

					const auto* p = static_cast<const uint8_t*>(code->GetBufferPointer());
					return {p, p + code->GetBufferSize()};
				}

				void descriptor_pool::init(ID3D12Device* dev, D3D12_DESCRIPTOR_HEAP_TYPE type)
				{
					m_dev = dev;
					m_type = type;
					m_step = dev->GetDescriptorHandleIncrementSize(type);
				}

				D3D12_CPU_DESCRIPTOR_HANDLE descriptor_pool::allocate()
				{
					if(m_free.empty())
					{
						constexpr UINT k_heap = 1024;
						const D3D12_DESCRIPTOR_HEAP_DESC d{m_type, k_heap, D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0};
						ComPtr<ID3D12DescriptorHeap> h;

						if(FAILED(m_dev->CreateDescriptorHeap(&d, IID_PPV_ARGS(&h)))) return {};

						const D3D12_CPU_DESCRIPTOR_HANDLE start = h->GetCPUDescriptorHandleForHeapStart();
						for(UINT i = k_heap; i-- > 0;)
							m_free.push_back({start.ptr + static_cast<SIZE_T>(i) * m_step});

						m_heaps.push_back(std::move(h));
					}

					const D3D12_CPU_DESCRIPTOR_HANDLE h = m_free.back();
					m_free.pop_back();

					return h;
				}

				void descriptor_pool::free(D3D12_CPU_DESCRIPTOR_HANDLE handle)
				{
					if(handle.ptr) m_free.push_back(handle);
				}

				buffer_impl::~buffer_impl()
				{
					m_owner.commands_of().forget(this);
					if(r.res) m_owner.retire(r.res);
				}

				texture_impl::~texture_impl()
				{
					m_owner.commands_of().forget(this);
					if(r.res) m_owner.retire(r.res);

					m_owner.srv_pool.free(srv);
					for(auto& [key, h] : m_rtv)
						m_owner.rtv_pool.free(h);

					m_owner.dsv_pool.free(m_dsv[0]);
					m_owner.dsv_pool.free(m_dsv[1]);
				}

				D3D12_CPU_DESCRIPTOR_HANDLE texture_impl::rtv(uint32_t layer, uint32_t level)
				{
					const uint32_t key = layer << 8 | level;
					if(auto found = m_rtv.find(key); found != m_rtv.end()) return found->second;

					D3D12_RENDER_TARGET_VIEW_DESC v{};
					v.Format = dxgi_format(m_desc.fmt);

					if(m_desc.kind == texture_kind::tex2d_array)
					{
						v.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2DARRAY;
						v.Texture2DArray.MipSlice = level;
						v.Texture2DArray.FirstArraySlice = layer;
						v.Texture2DArray.ArraySize = 1;
					}
					else if(m_desc.samples > 1)
					{
						v.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2DMS;
					}
					else
					{
						v.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
						v.Texture2D.MipSlice = level;
					}

					const D3D12_CPU_DESCRIPTOR_HANDLE h = m_owner.rtv_pool.allocate();
					m_owner.dev->CreateRenderTargetView(r.get(), &v, h);

					return m_rtv[key] = h;
				}

				D3D12_CPU_DESCRIPTOR_HANDLE texture_impl::dsv(bool read_only)
				{
					D3D12_CPU_DESCRIPTOR_HANDLE& h = m_dsv[read_only ? 1 : 0];
					if(h.ptr) return h;

					// (a depth that isn't sampled has no read-only view: nothing reads it while it is tested)
					if(read_only && !(m_desc.usage & texture_sampled)) return {};

					D3D12_DEPTH_STENCIL_VIEW_DESC v{};
					v.Format = DXGI_FORMAT_D32_FLOAT;
					v.ViewDimension = m_desc.samples > 1 ? D3D12_DSV_DIMENSION_TEXTURE2DMS : D3D12_DSV_DIMENSION_TEXTURE2D;
					v.Flags = read_only ? D3D12_DSV_FLAG_READ_ONLY_DEPTH : D3D12_DSV_FLAG_NONE;

					h = m_owner.dsv_pool.allocate();
					m_owner.dev->CreateDepthStencilView(r.get(), &v, h);

					return h;
				}

				shader_impl::shader_impl(const shader_desc& d)
				{
					m_desc = d;
					shapes.fill(texture_shape::tex2d);

					for(const stage_bindings* s : {&d.vertex, &d.fragment})
						for(size_t i = 0; i < s->textures.size(); ++i)
							if(s->textures[i] < k_texture_units && i < s->texture_shapes.size())
								shapes[s->textures[i]] = s->texture_shapes[i];
				}

				device_impl::device_impl(std::shared_ptr<d3d12::device> d, const device_options& o) : m_device(std::move(d))
				{
					m_frames = static_cast<int>(std::clamp<uint32_t>(o.frame_latency, 2, k_max_frames));
					m_views_per_slot = std::max(64u, o.frame_draws) * k_texture_units;
					m_upload_block = std::max(1u << 16, o.upload_block);
					m_caps.open_textures = true;

					dev = m_device->d3d();
					dev->QueryInterface(IID_PPV_ARGS(&m_info));

					m_cmd = std::make_unique<commands_impl>(*this);

					srv_pool.init(dev, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
					rtv_pool.init(dev, D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
					dsv_pool.init(dev, D3D12_DESCRIPTOR_HEAP_TYPE_DSV);

					// b0..b13 as root constant buffers, t0..t31, and the two stages' samplers
					D3D12_ROOT_PARAMETER params[k_constant_slots + 3]{};
					for(UINT i = 0; i < k_constant_slots; ++i)
					{
						params[i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
						params[i].Descriptor.ShaderRegister = i;
						params[i].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
					}

					const D3D12_DESCRIPTOR_RANGE views{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, k_texture_units, 0, 0, 0};
					const D3D12_DESCRIPTOR_RANGE samplers{D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER, k_sampler_slots, 0, 0, 0};

					D3D12_ROOT_PARAMETER& t = params[k_constant_slots];
					t.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
					t.DescriptorTable = {1, &views};
					t.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

					for(int s = 0; s < 2; ++s)
					{
						D3D12_ROOT_PARAMETER& p = params[k_constant_slots + 1 + s];
						p.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
						p.DescriptorTable = {1, &samplers};
						p.ShaderVisibility = s == 0 ? D3D12_SHADER_VISIBILITY_VERTEX : D3D12_SHADER_VISIBILITY_PIXEL;
					}

					D3D12_ROOT_SIGNATURE_DESC rd{};
					rd.NumParameters = static_cast<UINT>(std::size(params));
					rd.pParameters = params;
					rd.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;

					ComPtr<ID3DBlob> blob;
					ComPtr<ID3DBlob> errors;
					if(FAILED(D3D12SerializeRootSignature(&rd, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &errors)) ||
					   FAILED(dev->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&m_root))))
						return;

					for(int i = 0; i < m_frames; ++i)
						if(FAILED(dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&m_slots[i].allocator)))) return;

					if(FAILED(dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, m_slots[0].allocator.Get(), nullptr,
					                                 IID_PPV_ARGS(&m_list))))
						return;

					m_list->Close();

					const D3D12_DESCRIPTOR_HEAP_DESC vh{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,
					                                    m_views_per_slot * static_cast<uint32_t>(m_frames),
					                                    D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
					const D3D12_DESCRIPTOR_HEAP_DESC sh{D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER, k_sampler_sets * k_sampler_slots,
					                                    D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
					if(FAILED(dev->CreateDescriptorHeap(&vh, IID_PPV_ARGS(&m_view_heap))) ||
					   FAILED(dev->CreateDescriptorHeap(&sh, IID_PPV_ARGS(&m_sampler_heap))))
					{
						m_list.Reset();
						return;
					}

					m_view_step = dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
					m_sampler_step = dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER);

					// null views for the units a shader reads and nothing is bound to, by the shape it declares
					const D3D12_SRV_DIMENSION dims[5] = {D3D12_SRV_DIMENSION_TEXTURE2D, D3D12_SRV_DIMENSION_TEXTURE2DARRAY,
					                                     D3D12_SRV_DIMENSION_TEXTURE3D, D3D12_SRV_DIMENSION_TEXTURE2DMS,
					                                     D3D12_SRV_DIMENSION_TEXTURECUBE};
					for(int i = 0; i < 5; ++i)
					{
						D3D12_SHADER_RESOURCE_VIEW_DESC v{};
						v.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
						v.ViewDimension = dims[i];
						v.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;

						if(dims[i] == D3D12_SRV_DIMENSION_TEXTURE2D) v.Texture2D.MipLevels = 1;

						if(dims[i] == D3D12_SRV_DIMENSION_TEXTURE2DARRAY)
						{
							v.Texture2DArray.MipLevels = 1;
							v.Texture2DArray.ArraySize = 1;
						}

						if(dims[i] == D3D12_SRV_DIMENSION_TEXTURE3D) v.Texture3D.MipLevels = 1;

						if(dims[i] == D3D12_SRV_DIMENSION_TEXTURECUBE) v.TextureCube.MipLevels = 1;

						m_null[i] = srv_pool.allocate();
						dev->CreateShaderResourceView(nullptr, &v, m_null[i]);
					}

					const D3D12_QUERY_HEAP_DESC qh{D3D12_QUERY_HEAP_TYPE_TIMESTAMP, k_timers * 2 * 3, 0};
					dev->CreateQueryHeap(&qh, IID_PPV_ARGS(&m_timestamps));

					m_device->queue()->GetTimestampFrequency(&m_timer_frequency);

					m_fullscreen_vs = compile_hlsl(k_fullscreen_vs, "vs_5_0");

					depth_resolve_pso = internal_pipeline(compile_hlsl(k_depth_resolve_ps, "ps_5_0"), DXGI_FORMAT_UNKNOWN, true);
					copy_pso = internal_pipeline(compile_hlsl(k_copy_ps, "ps_5_0"), DXGI_FORMAT_B8G8R8A8_UNORM, false);
					copy_flip_pso = internal_pipeline(compile_hlsl(k_copy_flip_ps, "ps_5_0"), DXGI_FORMAT_B8G8R8A8_UNORM, false);

					begin();

					// (0, 0, 0, 1): what inputs no stream has read
					const D3D12_HEAP_PROPERTIES hp = heap(D3D12_HEAP_TYPE_DEFAULT);
					const D3D12_RESOURCE_DESC bd = raw_buffer(16);
					if(SUCCEEDED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COMMON, nullptr,
					                                          IID_PPV_ARGS(&m_zero_vb.res))))
					{
						const float zero[4] = {0.0f, 0.0f, 0.0f, 1.0f};
						const upload up = take(sizeof(zero), 16);
						std::memcpy(up.cpu, zero, sizeof(zero));

						transition(m_zero_vb, D3D12_RESOURCE_STATE_COPY_DEST);
						m_list->CopyBufferRegion(m_zero_vb.get(), 0, up.buffer, up.offset, sizeof(zero));
						transition(m_zero_vb, D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER);
					}
				}

				device_impl::~device_impl()
				{
					if(m_recording)
					{
						m_list->Close();
						m_recording = false;
					}

					for(slot& s : m_slots)
						if(s.fence) m_device->wait(s.fence);

					m_pipelines.clear();
				}

				std::string device_impl::adapter_name() const
				{
					std::string name = "?";
					ComPtr<IDXGIAdapter1> adapter;
					if(SUCCEEDED(m_device->factory()->EnumAdapterByLuid(dev->GetAdapterLuid(), IID_PPV_ARGS(&adapter))))
					{
						DXGI_ADAPTER_DESC1 ad{};
						adapter->GetDesc1(&ad);

						name.clear();
						for(const wchar_t* p = ad.Description; *p; ++p)
							name += *p < 128 ? static_cast<char>(*p) : '?';
					}

					return name;
				}

				uint32_t device_impl::max_samples(format f, uint32_t wanted) const
				{
					for(UINT s = std::min<UINT>(wanted, 8); s > 1; s /= 2)
					{
						D3D12_FEATURE_DATA_MULTISAMPLE_QUALITY_LEVELS q{dxgi_format(f), s, D3D12_MULTISAMPLE_QUALITY_LEVELS_FLAG_NONE, 0};

						if(SUCCEEDED(dev->CheckFeatureSupport(D3D12_FEATURE_MULTISAMPLE_QUALITY_LEVELS, &q, sizeof(q))) &&
						   q.NumQualityLevels > 0)
							return s;
					}

					return 1;
				}

				void device_impl::begin()
				{
					slot& s = m_slots[m_slot];
					if(s.fence) m_device->wait(s.fence);

					s.garbage.clear();

					// the chunks the last use of the slot didn't reach, and what was made for one big write, aren't kept
					if(s.chunk + 1 < s.chunks.size()) s.chunks.resize(s.chunk + 1);
					std::erase_if(s.chunks, [this](const chunk& c) { return c.size > m_upload_block; });
					s.chunk = 0;
					s.used = 0;

					s.allocator->Reset();
					m_list->Reset(s.allocator.Get(), nullptr);

					ID3D12DescriptorHeap* heaps[2] = {m_view_heap.Get(), m_sampler_heap.Get()};
					m_list->SetDescriptorHeaps(2, heaps);
					m_list->SetGraphicsRootSignature(m_root.Get());

					m_recording = true;
					m_view_ring = static_cast<uint32_t>(m_slot) * m_views_per_slot;
					m_view_used = 0;

					m_cmd->invalidate();
				}

				void device_impl::submit()
				{
					if(!m_recording) return;

					m_list->Close();

					ID3D12CommandList* lists[1] = {m_list.Get()};
					m_device->queue()->ExecuteCommandLists(1, lists);
					for(const auto& [f, value] : m_signals)
						m_device->queue()->Signal(f.Get(), value);

					m_signals.clear();
					m_slots[m_slot].fence = m_device->signal();
					m_slots[m_slot].serial = m_serial;

					m_recording = false;
					++m_serial;
				}

				void device_impl::flush()
				{
					submit();

					// (the same slot: it waits for what was just submitted)
					begin();
				}

				void device_impl::next_frame()
				{
					submit();
					m_slot = (m_slot + 1) % m_frames;

					begin();
				}

				bool device_impl::wait_serial(uint64_t serial)
				{
					if(serial == m_serial) next_frame();

					// a slot in use again was waited for
					for(int i = 0; i < m_frames; ++i)
						if(m_slots[i].fence && m_slots[i].serial == serial) m_device->wait(m_slots[i].fence);

					if(m_device->removed()) m_lost = true;
					return !m_lost;
				}

				void device_impl::wait_idle()
				{
					flush();
				}

				upload device_impl::take(uint64_t size, uint64_t align)
				{
					slot& s = m_slots[m_slot];
					for(;;)
					{
						if(s.chunk < s.chunks.size())
						{
							chunk& c = s.chunks[s.chunk];
							const uint64_t at = align_up(s.used, align);

							if(at + size <= c.size)
							{
								s.used = at + size;
								return {c.cpu + at, c.buffer->GetGPUVirtualAddress() + at, c.buffer.Get(), at};
							}

							++s.chunk;
							s.used = 0;
							continue;
						}

						chunk c;
						c.size = std::max(m_upload_block, align_up(size, 65536));

						const D3D12_HEAP_PROPERTIES hp = heap(D3D12_HEAP_TYPE_UPLOAD);
						const D3D12_RESOURCE_DESC bd = raw_buffer(c.size);
						if(FAILED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
						                                       IID_PPV_ARGS(&c.buffer))) ||
						   FAILED(c.buffer->Map(0, nullptr, reinterpret_cast<void**>(&c.cpu))))
						{
							static uint8_t scratch[1 << 16];
							return {scratch, 0, nullptr, 0};
						}

						// a big one-off goes in front of the ring's ordinary chunks, so they keep their order
						s.chunks.insert(s.chunks.begin() + static_cast<std::ptrdiff_t>(s.chunk), std::move(c));
						s.used = 0;
					}
				}

				void device_impl::transition(resource& r, D3D12_RESOURCE_STATES state)
				{
					if(!r.res || r.state == state) return;

					D3D12_RESOURCE_BARRIER b{};
					b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
					b.Transition.pResource = r.res.Get();
					b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
					b.Transition.StateBefore = r.state;
					b.Transition.StateAfter = state;

					m_list->ResourceBarrier(1, &b);

					r.state = state;
				}

				D3D12_CPU_DESCRIPTOR_HANDLE device_impl::view_heap_cpu(uint32_t at) const
				{
					D3D12_CPU_DESCRIPTOR_HANDLE h = m_view_heap->GetCPUDescriptorHandleForHeapStart();
					h.ptr += static_cast<SIZE_T>(at) * m_view_step;

					return h;
				}

				D3D12_GPU_DESCRIPTOR_HANDLE device_impl::view_heap_gpu(uint32_t at) const
				{
					D3D12_GPU_DESCRIPTOR_HANDLE h = m_view_heap->GetGPUDescriptorHandleForHeapStart();
					h.ptr += static_cast<UINT64>(at) * m_view_step;

					return h;
				}

				bool device_impl::take_views(uint32_t& at)
				{
					if(!view_room()) return false;

					at = m_view_ring + m_view_used;
					m_view_used += k_texture_units;
					return true;
				}

				D3D12_GPU_DESCRIPTOR_HANDLE device_impl::sampler_table(const sampler_desc* descs, int count)
				{
					std::string key(k_sampler_slots * sizeof(uint32_t), '\0');
					for(int i = 0; i < static_cast<int>(k_sampler_slots); ++i)
					{
						const uint32_t k = sampler_key(i < count ? descs[i] : sampler_desc{});
						std::memcpy(key.data() + i * sizeof(uint32_t), &k, sizeof(k));
					}

					uint32_t set = 0;
					if(auto found = m_sampler_sets.find(key); found != m_sampler_sets.end())
						set = found->second;
					else
					{
						set = static_cast<uint32_t>(m_sampler_sets.size());
						m_sampler_sets.emplace(std::move(key), set);

						D3D12_CPU_DESCRIPTOR_HANDLE at = m_sampler_heap->GetCPUDescriptorHandleForHeapStart();
						at.ptr += static_cast<SIZE_T>(set) * k_sampler_slots * m_sampler_step;

						for(int i = 0; i < static_cast<int>(k_sampler_slots); ++i, at.ptr += m_sampler_step)
							write_sampler(dev, at, i < count ? descs[i] : sampler_desc{});
					}

					D3D12_GPU_DESCRIPTOR_HANDLE h = m_sampler_heap->GetGPUDescriptorHandleForHeapStart();
					h.ptr += static_cast<UINT64>(set) * k_sampler_slots * m_sampler_step;

					return h;
				}

				ComPtr<ID3D12PipelineState> device_impl::internal_pipeline(const std::vector<uint8_t>& ps, DXGI_FORMAT rtv_format,
				                                                           bool write_depth)
				{
					if(ps.empty() || m_fullscreen_vs.empty() || !m_root) return nullptr;

					D3D12_GRAPHICS_PIPELINE_STATE_DESC d{};
					d.pRootSignature = m_root.Get();
					d.VS = {m_fullscreen_vs.data(), m_fullscreen_vs.size()};
					d.PS = {ps.data(), ps.size()};

					D3D12_RENDER_TARGET_BLEND_DESC& t = d.BlendState.RenderTarget[0];
					t.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
					t.SrcBlend = t.SrcBlendAlpha = D3D12_BLEND_ONE;
					t.DestBlend = t.DestBlendAlpha = D3D12_BLEND_ZERO;
					t.BlendOp = t.BlendOpAlpha = D3D12_BLEND_OP_ADD;
					t.LogicOp = D3D12_LOGIC_OP_NOOP;

					d.SampleMask = UINT_MAX;

					d.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
					d.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
					d.RasterizerState.DepthClipEnable = TRUE;

					d.DepthStencilState.DepthEnable = write_depth ? TRUE : FALSE;
					d.DepthStencilState.DepthWriteMask = write_depth ? D3D12_DEPTH_WRITE_MASK_ALL : D3D12_DEPTH_WRITE_MASK_ZERO;
					d.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_ALWAYS;

					d.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
					d.NumRenderTargets = rtv_format == DXGI_FORMAT_UNKNOWN ? 0 : 1;
					d.RTVFormats[0] = rtv_format;
					d.DSVFormat = write_depth ? DXGI_FORMAT_D32_FLOAT : DXGI_FORMAT_UNKNOWN;
					d.SampleDesc.Count = 1;

					ComPtr<ID3D12PipelineState> pso;
					dev->CreateGraphicsPipelineState(&d, IID_PPV_ARGS(&pso));

					return pso;
				}

				void device_impl::draw_fullscreen(ID3D12PipelineState* pso, D3D12_CPU_DESCRIPTOR_HANDLE srv)
				{
					if(!pso) return;

					uint32_t at = 0;
					if(!take_views(at)) return;

					D3D12_CPU_DESCRIPTOR_HANDLE views[k_texture_units];
					for(auto& v : views)
						v = m_null[0];

					views[0] = srv;

					const D3D12_CPU_DESCRIPTOR_HANDLE dst = view_heap_cpu(at);
					const UINT n = k_texture_units;
					dev->CopyDescriptors(1, &dst, &n, k_texture_units, views, nullptr, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

					const sampler_desc none{};
					const D3D12_GPU_DESCRIPTOR_HANDLE samplers = sampler_table(&none, 1);

					m_list->SetPipelineState(pso);

					m_list->SetGraphicsRootDescriptorTable(k_constant_slots, view_heap_gpu(at));
					m_list->SetGraphicsRootDescriptorTable(k_constant_slots + 1, samplers);
					m_list->SetGraphicsRootDescriptorTable(k_constant_slots + 2, samplers);

					m_list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
					m_list->DrawInstanced(3, 1, 0, 0);

					m_cmd->invalidate();
				}

				std::unique_ptr<buffer> device_impl::create_buffer(const buffer_desc& desc, const void* data)
				{
					if(desc.size == 0) return nullptr;

					auto b = std::make_unique<buffer_impl>(*this, desc);

					const D3D12_HEAP_PROPERTIES hp = heap(D3D12_HEAP_TYPE_DEFAULT);
					const D3D12_RESOURCE_DESC d = raw_buffer(align_up(desc.size, 256));
					if(FAILED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, D3D12_RESOURCE_STATE_COMMON, nullptr,
					                                       IID_PPV_ARGS(&b->r.res))))
						return nullptr;

					if(data) m_cmd->write_buffer(*b, 0, data, static_cast<size_t>(desc.size));

					return b;
				}

				std::unique_ptr<texture> device_impl::create_texture(const texture_desc& desc, const void* pixels, uint32_t row_bytes)
				{
					if(desc.width == 0 || desc.height == 0 || (desc.usage & texture_shared)) return nullptr;

					texture_desc td = desc;
					const bool is3d = td.kind == texture_kind::tex3d;
					const bool depth = (td.usage & texture_depth) != 0;
					const bool readable = (td.usage & texture_sampled) != 0;

					if(td.levels != 1) td.levels = full_levels(td.width, td.height, is3d ? td.depth : 1);

					td.samples = std::max(1u, td.samples);

					D3D12_RESOURCE_DESC d{};
					d.Dimension = is3d ? D3D12_RESOURCE_DIMENSION_TEXTURE3D : D3D12_RESOURCE_DIMENSION_TEXTURE2D;
					d.Width = td.width;
					d.Height = td.height;
					d.DepthOrArraySize = static_cast<UINT16>(td.kind == texture_kind::tex2d ? 1u : std::max(1u, td.depth));
					d.MipLevels = static_cast<UINT16>(td.levels);
					d.Format = depth ? (readable ? DXGI_FORMAT_R32_TYPELESS : DXGI_FORMAT_D32_FLOAT) : dxgi_format(td.fmt);
					d.SampleDesc.Count = td.samples;

					D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COPY_DEST;
					D3D12_CLEAR_VALUE clear{};
					const D3D12_CLEAR_VALUE* clear_value = nullptr;

					if(depth)
					{
						// a 32-bit float depth (reversed depth keeps its precision far away) that reads as R32_FLOAT
						d.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL |
						          (readable ? D3D12_RESOURCE_FLAG_NONE : D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE);
						state = D3D12_RESOURCE_STATE_DEPTH_WRITE;

						clear.Format = DXGI_FORMAT_D32_FLOAT;
						clear.DepthStencil.Depth = 1.0f;
						clear_value = &clear;
					}
					else if(td.usage & texture_render_target)
					{
						d.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
						state = D3D12_RESOURCE_STATE_RENDER_TARGET;
					}

					auto t = std::make_unique<texture_impl>(*this, td);

					const D3D12_HEAP_PROPERTIES hp = heap(D3D12_HEAP_TYPE_DEFAULT);
					if(FAILED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, state, clear_value, IID_PPV_ARGS(&t->r.res))))
						return nullptr;

					t->r.state = state;

					if(readable)
					{
						D3D12_SHADER_RESOURCE_VIEW_DESC v{};
						v.Format = depth ? DXGI_FORMAT_R32_FLOAT : dxgi_format(td.fmt);
						v.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;

						if(is3d)
						{
							v.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE3D;
							v.Texture3D.MipLevels = td.levels;
						}
						else if(td.kind == texture_kind::tex2d_array)
						{
							v.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DARRAY;
							v.Texture2DArray.MipLevels = td.levels;
							v.Texture2DArray.ArraySize = d.DepthOrArraySize;
						}
						else if(td.samples > 1)
						{
							v.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DMS;
						}
						else
						{
							v.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
							v.Texture2D.MipLevels = td.levels;
						}

						t->srv = srv_pool.allocate();
						dev->CreateShaderResourceView(t->r.get(), &v, t->srv);
					}

					if(pixels) m_cmd->write_texture(*t, 0, 0, {0, 0, 0, td.width, td.height, 1}, pixels, row_bytes);

					return t;
				}

				std::unique_ptr<readback> device_impl::create_readback(format fmt, uint32_t width, uint32_t height)
				{
					if(width == 0 || height == 0) return nullptr;

					texture_desc desc;
					desc.fmt = fmt;
					desc.width = width;
					desc.height = height;

					const auto pitch =
						static_cast<uint32_t>(align_up(uint64_t(width) * format_bytes(fmt), D3D12_TEXTURE_DATA_PITCH_ALIGNMENT));
					auto r = std::make_unique<readback_impl>(*this, desc, pitch);

					const D3D12_HEAP_PROPERTIES hp = heap(D3D12_HEAP_TYPE_READBACK);
					const D3D12_RESOURCE_DESC bd = raw_buffer(uint64_t(pitch) * height);
					if(FAILED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
					                                       IID_PPV_ARGS(&r->buffer))))
						return nullptr;

					return r;
				}

				readback_impl::~readback_impl()
				{
					if(buffer) m_owner.retire(buffer);
				}

				const uint8_t* readback_impl::map(uint32_t& row_pitch)
				{
					if(!m_owner.wait_serial(serial)) return nullptr;

					void* p = nullptr;
					if(FAILED(buffer->Map(0, nullptr, &p))) return nullptr;

					row_pitch = pitch;
					return static_cast<const uint8_t*>(p);
				}

				void readback_impl::unmap()
				{
					const D3D12_RANGE none{0, 0};
					buffer->Unmap(0, &none);
				}

				std::unique_ptr<texture> device_impl::open_texture(HANDLE shared, const texture_desc& desc)
				{
					auto t = std::make_unique<texture_impl>(*this, desc);
					if(FAILED(dev->OpenSharedHandle(shared, IID_PPV_ARGS(&t->r.res)))) return nullptr;

					if(desc.usage & texture_sampled) make_srv(*t);

					return t;
				}

				// a 2D texture of one level
				void device_impl::make_srv(texture_impl& t)
				{
					D3D12_SHADER_RESOURCE_VIEW_DESC v{};
					v.Format = dxgi_format(t.desc().fmt);
					v.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
					v.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
					v.Texture2D.MipLevels = 1;

					t.srv = srv_pool.allocate();
					dev->CreateShaderResourceView(t.r.get(), &v, t.srv);
				}

				std::unique_ptr<device> device_impl::share(const device_options& o)
				{
					auto made = std::make_unique<device_impl>(m_device, o);
					if(!made->valid()) return nullptr;

					return made;
				}

				void device_impl::publish(texture& t)
				{
					transition(static_cast<texture_impl&>(t).r, k_sampled);
					next_frame();
				}

				std::unique_ptr<texture> device_impl::view_of(std::shared_ptr<texture> t)
				{
					auto* from = dynamic_cast<texture_impl*>(t.get());
					if(!from || !from->srv.ptr || from->desc().kind != texture_kind::tex2d || from->desc().levels != 1) return nullptr;

					texture_desc d = from->desc();
					d.usage = texture_sampled;

					// the state it is published in, never left here
					auto made = std::make_unique<texture_impl>(*this, d);
					made->r.res = from->r.res;
					made->r.state = k_sampled;
					make_srv(*made);
					return made;
				}

				std::unique_ptr<fence> device_impl::open_fence(HANDLE shared)
				{
					auto f = std::make_unique<fence_impl>();
					if(FAILED(dev->OpenSharedHandle(shared, IID_PPV_ARGS(&f->handle)))) return nullptr;

					return f;
				}

				void device_impl::acquire(texture&, fence& f, uint64_t value)
				{
					m_device->queue()->Wait(static_cast<fence_impl&>(f).handle.Get(), value);
				}

				void device_impl::release(texture& t, fence& f, uint64_t value, bool now)
				{
					transition(static_cast<texture_impl&>(t).r, D3D12_RESOURCE_STATE_COMMON);
					m_signals.emplace_back(static_cast<fence_impl&>(f).handle, value);
					if(now) next_frame();
				}

				const sampler* device_impl::get_sampler(const sampler_desc& desc)
				{
					const uint32_t key = sampler_key(desc);
					auto& s = m_samplers[key];
					if(!s) s = std::make_unique<sampler_impl>(desc);

					return s.get();
				}

				std::unique_ptr<shader> device_impl::create_shader(const shader_desc& desc, std::string& error)
				{
					if(desc.vs.empty() || desc.ps.empty())
					{
						error = "no shader code";
						return nullptr;
					}

					return std::make_unique<shader_impl>(desc);
				}

				void device_impl::forget_shader(const shader* s)
				{
					m_cmd->forget(s);
					std::erase_if(m_pipelines,
					              [&](const auto& p)
					              {
									  if(!key_has_shader(p.first, s)) return false;

									  // frames on their way may draw with it
									  if(p.second) retire(p.second->pso);

									  return true;
								  });

					m_cmd->invalidate();
				}

				const pipeline* device_impl::get_pipeline(const pipeline_desc& desc)
				{
					std::string key = pipeline_key(desc);
					if(auto found = m_pipelines.find(key); found != m_pipelines.end()) return found->second.get();

					auto p = std::make_unique<pipeline_impl>(desc);
					const shader* program = desc.program;
					if(!program)
					{
						m_pipelines[std::move(key)] = nullptr;
						return nullptr;
					}

					std::vector<D3D12_INPUT_ELEMENT_DESC> elements;
					for(const shader_input& input : program->desc().inputs)
					{
						D3D12_INPUT_ELEMENT_DESC e{};
						e.SemanticName = input.semantic.c_str();
						e.SemanticIndex = input.semantic_index;

						bool found = false;
						for(size_t s = 0; s < desc.streams.size() && !found; ++s)
							for(const vertex_attribute& a : desc.streams[s].attributes)
								if(a.location == input.location)
								{
									const bool instanced = desc.streams[s].per_instance;

									e.Format = dxgi_format(a.fmt);
									e.InputSlot = static_cast<UINT>(s);
									e.AlignedByteOffset = a.offset;
									e.InputSlotClass = instanced ? D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA
									                             : D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA;
									e.InstanceDataStepRate = instanced ? 1 : 0;

									found = true;
									break;
								}

						if(!found)
						{
							e.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
							e.InputSlot = static_cast<UINT>(desc.streams.size());
							e.InputSlotClass = D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA;

							p->needs_zero = true;
						}

						elements.push_back(e);
					}

					const bool has_depth = desc.depth_format != format::unknown;
					const bool depth_on = desc.depth_test && has_depth;

					D3D12_GRAPHICS_PIPELINE_STATE_DESC d{};
					d.pRootSignature = m_root.Get();
					d.VS = {program->desc().vs.data(), program->desc().vs.size()};
					d.PS = {program->desc().ps.data(), program->desc().ps.size()};

					d.BlendState.AlphaToCoverageEnable = desc.blend.alpha_to_coverage && desc.samples > 1 ? TRUE : FALSE;

					D3D12_RENDER_TARGET_BLEND_DESC& t = d.BlendState.RenderTarget[0];
					t.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;

					const D3D12_BLEND_OP ops[] = {D3D12_BLEND_OP_ADD, D3D12_BLEND_OP_MIN, D3D12_BLEND_OP_MAX};
					t.BlendOp = ops[static_cast<int>(desc.blend.op)];
					t.BlendOpAlpha = t.BlendOp;
					t.LogicOp = D3D12_LOGIC_OP_NOOP;

					t.BlendEnable = desc.blend.enabled ? TRUE : FALSE;
					t.SrcBlend = blend_of(desc.blend.src);
					t.DestBlend = blend_of(desc.blend.dst);
					t.SrcBlendAlpha = blend_of(desc.blend.src_alpha);
					t.DestBlendAlpha = blend_of(desc.blend.dst_alpha);

					d.SampleMask = UINT_MAX;

					d.RasterizerState.FillMode = desc.wireframe ? D3D12_FILL_MODE_WIREFRAME : D3D12_FILL_MODE_SOLID;
					d.RasterizerState.CullMode = desc.cull_back ? D3D12_CULL_MODE_BACK : D3D12_CULL_MODE_NONE;
					d.RasterizerState.FrontCounterClockwise = FALSE;
					d.RasterizerState.DepthClipEnable = desc.depth_clip ? TRUE : FALSE;
					d.RasterizerState.MultisampleEnable = TRUE;

					d.DepthStencilState.DepthEnable = depth_on ? TRUE : FALSE;
					d.DepthStencilState.DepthWriteMask =
						depth_on && desc.depth_write ? D3D12_DEPTH_WRITE_MASK_ALL : D3D12_DEPTH_WRITE_MASK_ZERO;
					d.DepthStencilState.DepthFunc = compare_of(desc.depth_compare);

					d.InputLayout = {elements.empty() ? nullptr : elements.data(), static_cast<UINT>(elements.size())};
					d.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;

					d.NumRenderTargets = desc.target_count;
					for(uint32_t i = 0; i < desc.target_count; ++i)
						d.RTVFormats[i] = dxgi_format(desc.targets[i]);

					d.DSVFormat = has_depth ? DXGI_FORMAT_D32_FLOAT : DXGI_FORMAT_UNKNOWN;
					d.SampleDesc.Count = std::max(1u, desc.samples);

					if(const HRESULT hr = dev->CreateGraphicsPipelineState(&d, IID_PPV_ARGS(&p->pso)); FAILED(hr))
					{
						m_notes.push_back(std::format("error: Direct3D 12 refused a pipeline of {} (0x{:08x})", program->desc().name,
						                              static_cast<uint32_t>(hr)));
						m_pipelines[std::move(key)] = nullptr;
						return nullptr;
					}

					p->topology =
						desc.prim == topology::triangle_strip ? D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP : D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
					p->depth_writes = depth_on && desc.depth_write;

					pipeline_impl* out = p.get();
					m_pipelines[std::move(key)] = std::move(p);
					return out;
				}

				std::unique_ptr<swap_chain> device_impl::create_swap_chain(HWND window, uint32_t width, uint32_t height,
				                                                           const swap_chain_options& options)
				{
					d3d12::surface_options so;
					so.composition = false;
					so.buffers = std::max(3u, options.buffers);
					so.allow_tearing = options.vsync_off_tears;

					auto s = d3d12::surface::create(m_device, window, static_cast<int>(width), static_cast<int>(height), so);
					if(!s) return nullptr;

					return std::make_unique<swap_chain_impl>(*this, std::move(s));
				}

				// A ring of 3 frames: a frame's timestamps are resolved at the start of the next one and read 3 frames later.
				void device_impl::timers_new_frame(bool enabled)
				{
					if(!m_timestamps || !m_recording) return;

					if(!m_timer_readback)
					{
						const D3D12_HEAP_PROPERTIES hp = heap(D3D12_HEAP_TYPE_READBACK);
						const D3D12_RESOURCE_DESC bd = raw_buffer(k_timers * 2 * 3 * sizeof(uint64_t));
						if(FAILED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
						                                       IID_PPV_ARGS(&m_timer_readback))))
							return;
					}

					for(int i = 0; i < k_timers; ++i)
						if(timer_used[i][timer_ring] && !timer_resolved[i][timer_ring])
						{
							const UINT q = timer_query(i, timer_ring, 0);
							m_list->ResolveQueryData(m_timestamps.Get(), D3D12_QUERY_TYPE_TIMESTAMP, q, 2, m_timer_readback.Get(),
							                         q * sizeof(uint64_t));
							timer_resolved[i][timer_ring] = true;
						}

					timers_on = enabled;
					if(!enabled) return;

					timer_ring = (timer_ring + 1) % 3;
					const int ring = timer_ring;

					const D3D12_RANGE range{0, k_timers * 2 * 3 * sizeof(uint64_t)};
					void* mapped = nullptr;

					const bool read = SUCCEEDED(m_timer_readback->Map(0, &range, &mapped));
					for(int i = 0; i < k_timers; ++i)
					{
						if(!timer_used[i][ring] || !timer_resolved[i][ring] || !read || !m_timer_frequency)
							m_timer_ms[i] = 0.0f;
						else
						{
							uint64_t t[2];
							std::memcpy(t, static_cast<const uint8_t*>(mapped) + timer_query(i, ring, 0) * sizeof(uint64_t), sizeof(t));

							m_timer_ms[i] =
								t[1] >= t[0]
									? static_cast<float>(static_cast<double>(t[1] - t[0]) * 1000.0 / static_cast<double>(m_timer_frequency))
									: 0.0f;
						}

						timer_used[i][ring] = false;
						timer_resolved[i][ring] = false;
					}

					if(read)
					{
						const D3D12_RANGE none{0, 0};
						m_timer_readback->Unmap(0, &none);
					}
				}

				std::vector<std::string> device_impl::debug_messages()
				{
					std::vector<std::string> out = std::move(m_notes);
					m_notes.clear();
					if(!m_info) return out;

					const UINT64 count = m_info->GetNumStoredMessages();
					std::vector<char> bytes;
					for(UINT64 i = 0; i < count; ++i)
					{
						SIZE_T size = 0;
						if(FAILED(m_info->GetMessage(i, nullptr, &size)) || size == 0) continue;

						bytes.resize(size);
						auto* message = reinterpret_cast<D3D12_MESSAGE*>(bytes.data());
						if(FAILED(m_info->GetMessage(i, message, &size)) || message->Severity > D3D12_MESSAGE_SEVERITY_WARNING) continue;

						std::string text(message->pDescription, message->DescriptionByteLength ? message->DescriptionByteLength - 1 : 0);
						if(m_seen.size() >= 200 || std::find(m_seen.begin(), m_seen.end(), text) != m_seen.end()) continue;

						m_seen.push_back(text);
						out.push_back((message->Severity == D3D12_MESSAGE_SEVERITY_WARNING ? "warning: " : "error: ") + text);
					}

					m_info->ClearStoredMessages();
					return out;
				}

				bool swap_chain_impl::resize(uint32_t width, uint32_t height)
				{
					m_owner.flush();

					return m_surface->resize(static_cast<int>(width), static_cast<int>(height));
				}

				void swap_chain_impl::copy_from(texture& frame, bool flip_rows)
				{
					auto& f = static_cast<texture_impl&>(frame);

					if(!m_surface->back_buffer() || !f.srv.ptr) return;

					m_owner.make_room();

					resource back{m_surface->back_buffer(), D3D12_RESOURCE_STATE_PRESENT};
					m_owner.transition(back, D3D12_RESOURCE_STATE_RENDER_TARGET);
					m_owner.transition(f.r, k_sampled);

					ID3D12GraphicsCommandList* list = m_owner.list();
					const D3D12_CPU_DESCRIPTOR_HANDLE rtv = m_surface->rtv();
					list->OMSetRenderTargets(1, &rtv, FALSE, nullptr);

					const D3D12_VIEWPORT vp{0.0f, 0.0f, static_cast<float>(m_surface->width()), static_cast<float>(m_surface->height()),
					                        0.0f, 1.0f};
					const D3D12_RECT all{0, 0, m_surface->width(), m_surface->height()};
					list->RSSetViewports(1, &vp);
					list->RSSetScissorRects(1, &all);

					m_owner.draw_fullscreen(flip_rows ? m_owner.copy_flip_pso.Get() : m_owner.copy_pso.Get(), f.srv);

					m_owner.transition(back, D3D12_RESOURCE_STATE_PRESENT);
				}

				present_result swap_chain_impl::present(bool vsync)
				{
					const present_result r = m_surface->present(vsync ? 1 : 0);
					if(r == present_result::lost) m_owner.set_lost();

					return r;
				}
			} // namespace d12

			std::unique_ptr<device> create_d3d12(const device_options& o)
			{
				d3d12::device::options dopt;
				dopt.adapter_luid = o.adapter_luid;
				dopt.choice = o.choice;
				dopt.force_warp = o.force_warp;

				auto d = d3d12::device::create(dopt);
				if(!d) return nullptr;

				auto made = std::make_unique<d12::device_impl>(std::move(d), o);
				if(!made->valid()) return nullptr;

				return made;
			}
		} // namespace gpu
	} // namespace display
} // namespace yurba
