#include "internal.h"

#include <d3dcompiler.h>

#include <algorithm>
#include <cstring>
#include <type_traits>

namespace yurba
{
	namespace display
	{
		namespace gpu
		{
			namespace d11
			{
				namespace
				{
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
					// a clear inside the scissor rectangle: every colour target and the depth
					const char* k_clear_ps = R"(
cbuffer C : register(b0) { float4 color; float4 depth; };
struct O {
    float4 c0 : SV_Target0; float4 c1 : SV_Target1; float4 c2 : SV_Target2; float4 c3 : SV_Target3;
    float4 c4 : SV_Target4; float4 c5 : SV_Target5; float4 c6 : SV_Target6; float4 c7 : SV_Target7;
    float d : SV_Depth;
};
O main(float4 pos : SV_Position) {
    O o;
    o.c0 = color; o.c1 = color; o.c2 = color; o.c3 = color; o.c4 = color; o.c5 = color; o.c6 = color; o.c7 = color;
    o.d = depth.x;
    return o;
}
)";
					// sample 0 of a multisampled depth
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

					template<class T>
					ComPtr<T> compile(ID3D11Device* dev, const char* source, const char* target)
					{
						ComPtr<ID3DBlob> code;
						ComPtr<ID3DBlob> errors;
						if(FAILED(D3DCompile(source, std::strlen(source), nullptr, nullptr, nullptr, "main", target,
						                     D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors)))
							return nullptr;

						ComPtr<T> shader;
						if constexpr(std::is_same_v<T, ID3D11VertexShader>)
							dev->CreateVertexShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &shader);
						else
							dev->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &shader);

						return shader;
					}

					D3D11_BLEND blend_of(blend_factor f)
					{
						switch(f)
						{
						case blend_factor::zero:
							return D3D11_BLEND_ZERO;
						case blend_factor::src_alpha:
							return D3D11_BLEND_SRC_ALPHA;
						case blend_factor::inv_src_alpha:
							return D3D11_BLEND_INV_SRC_ALPHA;
						case blend_factor::inv_src1_color:
							return D3D11_BLEND_INV_SRC1_COLOR;
						case blend_factor::inv_src1_alpha:
							return D3D11_BLEND_INV_SRC1_ALPHA;
						default:
							return D3D11_BLEND_ONE;
						}
					}

					D3D11_COMPARISON_FUNC compare_of(compare c)
					{
						switch(c)
						{
						case compare::never:
							return D3D11_COMPARISON_NEVER;
						case compare::greater:
							return D3D11_COMPARISON_GREATER;
						case compare::always:
							return D3D11_COMPARISON_ALWAYS;
						default:
							return D3D11_COMPARISON_LESS;
						}
					}

					// a depth texture that is sampled is made typeless, read as R32_FLOAT
					bool readable_depth(const texture_desc& d)
					{
						return (d.usage & texture_depth) && (d.usage & texture_sampled);
					}
				} // namespace

				ComPtr<ID3D11VertexShader> compile_vs(ID3D11Device* dev, const char* source)
				{
					return compile<ID3D11VertexShader>(dev, source, "vs_5_0");
				}

				ComPtr<ID3D11PixelShader> compile_ps(ID3D11Device* dev, const char* source)
				{
					return compile<ID3D11PixelShader>(dev, source, "ps_5_0");
				}

				buffer_impl::~buffer_impl()
				{
					m_owner.commands_of().forget(this);
				}

				texture_impl::texture_impl(device_impl& owner, const texture_desc& d, ComPtr<ID3D11Resource> r)
					: m_owner(owner), m_resource(std::move(r))
				{
					m_desc = d;
				}

				texture_impl::~texture_impl()
				{
					m_owner.commands_of().forget(this);
				}

				ID3D11ShaderResourceView* texture_impl::srv()
				{
					if(m_srv || !(m_desc.usage & texture_sampled)) return m_srv.Get();

					D3D11_SHADER_RESOURCE_VIEW_DESC v{};
					v.Format = m_desc.fmt == format::d32_float ? DXGI_FORMAT_R32_FLOAT : dxgi_format(m_desc.fmt);
					if(m_desc.kind == texture_kind::tex3d)
					{
						v.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE3D;
						v.Texture3D.MipLevels = static_cast<UINT>(-1);
					}
					else if(m_desc.kind == texture_kind::tex2d_array)
					{
						v.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
						v.Texture2DArray.MipLevels = static_cast<UINT>(-1);
						v.Texture2DArray.ArraySize = m_desc.depth;
					}
					else if(m_desc.samples > 1)
					{
						v.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DMS;
					}
					else
					{
						v.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
						v.Texture2D.MipLevels = static_cast<UINT>(-1);
					}

					m_owner.dev()->CreateShaderResourceView(m_resource.Get(), &v, &m_srv);
					return m_srv.Get();
				}

				ID3D11RenderTargetView* texture_impl::rtv(uint32_t layer, uint32_t level)
				{
					const uint32_t key = layer << 8 | level;
					if(auto found = m_rtv.find(key); found != m_rtv.end()) return found->second.Get();

					D3D11_RENDER_TARGET_VIEW_DESC v{};
					v.Format = dxgi_format(m_desc.fmt);
					if(m_desc.kind == texture_kind::tex2d_array)
					{
						v.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2DARRAY;
						v.Texture2DArray.MipSlice = level;
						v.Texture2DArray.FirstArraySlice = layer;
						v.Texture2DArray.ArraySize = 1;
					}
					else if(m_desc.samples > 1)
					{
						v.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2DMS;
					}
					else
					{
						v.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
						v.Texture2D.MipSlice = level;
					}

					ComPtr<ID3D11RenderTargetView> view;
					m_owner.dev()->CreateRenderTargetView(m_resource.Get(), &v, &view);
					return (m_rtv[key] = view).Get();
				}

				ID3D11DepthStencilView* texture_impl::dsv(bool read_only)
				{
					ComPtr<ID3D11DepthStencilView>& view = m_dsv[read_only ? 1 : 0];
					if(view || !(m_desc.usage & texture_depth)) return view.Get();

					D3D11_DEPTH_STENCIL_VIEW_DESC v{};
					v.Format = DXGI_FORMAT_D32_FLOAT;
					v.ViewDimension = m_desc.samples > 1 ? D3D11_DSV_DIMENSION_TEXTURE2DMS : D3D11_DSV_DIMENSION_TEXTURE2D;
					v.Flags = read_only ? D3D11_DSV_READ_ONLY_DEPTH : 0;

					m_owner.dev()->CreateDepthStencilView(m_resource.Get(), &v, &view);
					return view.Get();
				}

				device_impl::device_impl(std::shared_ptr<d3d11::device> d) : m_device(std::move(d))
				{
					m_dev = m_device->d3d();
					m_ctx = m_device->context();

					m_caps.generate_mips = true;
					m_caps.shared_textures = true;

					m_dev->QueryInterface(IID_PPV_ARGS(&m_info));

					fullscreen_vs = compile_vs(m_dev, k_fullscreen_vs);
					clear_ps = compile_ps(m_dev, k_clear_ps);
					depth_resolve_ps = compile_ps(m_dev, k_depth_resolve_ps);
					copy_ps = compile_ps(m_dev, k_copy_ps);
					copy_flip_ps = compile_ps(m_dev, k_copy_flip_ps);

					D3D11_BUFFER_DESC cb{};
					cb.ByteWidth = 32;
					cb.Usage = D3D11_USAGE_DEFAULT;
					cb.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
					m_dev->CreateBuffer(&cb, nullptr, &clear_cb);

					const float zero[4] = {0.0f, 0.0f, 0.0f, 1.0f};
					D3D11_BUFFER_DESC vb{};
					vb.ByteWidth = sizeof(zero);
					vb.Usage = D3D11_USAGE_IMMUTABLE;
					vb.BindFlags = D3D11_BIND_VERTEX_BUFFER;

					const D3D11_SUBRESOURCE_DATA init{zero, 0, 0};
					m_dev->CreateBuffer(&vb, &init, &zero_vb);

					D3D11_RASTERIZER_DESC rd{};
					rd.FillMode = D3D11_FILL_SOLID;
					rd.CullMode = D3D11_CULL_NONE;
					rd.DepthClipEnable = TRUE;
					m_dev->CreateRasterizerState(&rd, &plain_rs);

					rd.ScissorEnable = TRUE;
					m_dev->CreateRasterizerState(&rd, &scissor_rs);

					D3D11_DEPTH_STENCIL_DESC dd{};
					dd.DepthEnable = TRUE;
					dd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
					dd.DepthFunc = D3D11_COMPARISON_ALWAYS;
					m_dev->CreateDepthStencilState(&dd, &always_ds);

					dd.DepthEnable = FALSE;
					dd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
					m_dev->CreateDepthStencilState(&dd, &off_ds);

					D3D11_BLEND_DESC bd{};
					bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
					bd.RenderTarget[0].SrcBlend = bd.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
					bd.RenderTarget[0].DestBlend = bd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ZERO;
					bd.RenderTarget[0].BlendOp = bd.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
					m_dev->CreateBlendState(&bd, &opaque_bs);

					m_cmd = std::make_unique<commands_impl>(*this);
				}

				device_impl::~device_impl()
				{
					m_ctx->ClearState();
					m_ctx->Flush();
					m_pipelines.clear();
				}

				std::string device_impl::adapter_name() const
				{
					ComPtr<IDXGIDevice> dxgi;
					ComPtr<IDXGIAdapter> adapter;
					DXGI_ADAPTER_DESC ad{};
					if(SUCCEEDED(m_dev->QueryInterface(IID_PPV_ARGS(&dxgi))) && SUCCEEDED(dxgi->GetAdapter(&adapter)))
						adapter->GetDesc(&ad);

					std::string name;
					for(const wchar_t* p = ad.Description; *p; ++p)
						name += *p < 128 ? static_cast<char>(*p) : '?';

					return name;
				}

				uint32_t device_impl::max_samples(format f, uint32_t wanted) const
				{
					for(UINT s = std::min<UINT>(wanted, D3D11_MAX_MULTISAMPLE_SAMPLE_COUNT); s > 1; s /= 2)
					{
						UINT quality = 0;
						if(SUCCEEDED(m_dev->CheckMultisampleQualityLevels(dxgi_format(f), s, &quality)) && quality > 0) return s;
					}

					return 1;
				}

				std::unique_ptr<buffer> device_impl::create_buffer(const buffer_desc& desc, const void* data)
				{
					if(desc.size == 0 || desc.size > 0xffffffffu) return nullptr;

					D3D11_BUFFER_DESC d{};
					d.ByteWidth = static_cast<UINT>(desc.size);
					d.Usage = D3D11_USAGE_DEFAULT;
					d.BindFlags = ((desc.usage & buffer_vertex) ? D3D11_BIND_VERTEX_BUFFER : 0) |
					              ((desc.usage & buffer_index) ? D3D11_BIND_INDEX_BUFFER : 0);

					const D3D11_SUBRESOURCE_DATA init{data, 0, 0};
					ComPtr<ID3D11Buffer> b;
					if(FAILED(m_dev->CreateBuffer(&d, data ? &init : nullptr, &b))) return nullptr;

					return std::make_unique<buffer_impl>(*this, desc, std::move(b));
				}

				std::unique_ptr<texture> device_impl::create_texture(const texture_desc& desc, const void* pixels, uint32_t row_bytes)
				{
					if(desc.width == 0 || desc.height == 0) return nullptr;

					texture_desc d = desc;
					const bool depth = (d.usage & texture_depth) != 0;
					const DXGI_FORMAT fmt =
						depth ? (readable_depth(d) ? DXGI_FORMAT_R32_TYPELESS : DXGI_FORMAT_D32_FLOAT) : dxgi_format(d.fmt);

					// a chain the device makes needs a format it can make it for, and a render target binding
					if(d.levels != 1)
					{
						UINT support = 0;
						if(FAILED(m_dev->CheckFormatSupport(fmt, &support)) || !(support & D3D11_FORMAT_SUPPORT_MIP_AUTOGEN))
							d.levels = 1;
						else
							d.levels = full_levels(d.width, d.height, d.kind == texture_kind::tex3d ? d.depth : 1);
					}

					const bool mips = d.levels > 1;
					UINT bind = 0;
					if(d.usage & texture_sampled) bind |= D3D11_BIND_SHADER_RESOURCE;
					if((d.usage & (texture_render_target | texture_shared)) || mips) bind |= D3D11_BIND_RENDER_TARGET;
					if(depth) bind |= D3D11_BIND_DEPTH_STENCIL;

					const UINT misc = mips ? D3D11_RESOURCE_MISC_GENERATE_MIPS : 0;
					ComPtr<ID3D11Resource> r;
					HRESULT hr = E_FAIL;

					if(d.kind == texture_kind::tex3d)
					{
						D3D11_TEXTURE3D_DESC t{};
						t.Width = d.width;
						t.Height = d.height;
						t.Depth = d.depth;
						t.MipLevels = mips ? 0 : 1;
						t.Format = fmt;
						t.Usage = D3D11_USAGE_DEFAULT;
						t.BindFlags = bind;
						t.MiscFlags = misc;

						ComPtr<ID3D11Texture3D> tex;
						hr = m_dev->CreateTexture3D(&t, nullptr, &tex);
						r = tex;
					}
					else
					{
						D3D11_TEXTURE2D_DESC t{};
						t.Width = d.width;
						t.Height = d.height;
						t.MipLevels = mips ? 0 : 1;
						t.ArraySize = d.kind == texture_kind::tex2d_array ? std::max(1u, d.depth) : 1;
						t.Format = fmt;
						t.SampleDesc.Count = std::max(1u, d.samples);
						t.Usage = D3D11_USAGE_DEFAULT;
						t.BindFlags = bind;
						t.MiscFlags = misc;

						const D3D11_SUBRESOURCE_DATA init{pixels, row_bytes, 0};
						const bool with_pixels = pixels && !mips && t.ArraySize == 1 && t.SampleDesc.Count == 1;

						ComPtr<ID3D11Texture2D> tex;
						hr = m_dev->CreateTexture2D(&t, with_pixels ? &init : nullptr, &tex);
						r = tex;
					}

					if(FAILED(hr)) return nullptr;

					auto t = std::make_unique<texture_impl>(*this, d, std::move(r));
					if((d.usage & texture_sampled) && !t->srv()) return nullptr;

					return t;
				}

				std::unique_ptr<texture> device_impl::wrap_texture(void* native, const texture_desc& desc)
				{
					auto* t = static_cast<ID3D11Texture2D*>(native);
					if(!t) return nullptr;

					return std::make_unique<texture_impl>(*this, desc, ComPtr<ID3D11Resource>(t));
				}

				std::unique_ptr<readback> device_impl::create_readback(format fmt, uint32_t width, uint32_t height)
				{
					D3D11_TEXTURE2D_DESC d{};
					d.Width = width;
					d.Height = height;
					d.MipLevels = 1;
					d.ArraySize = 1;
					d.Format = dxgi_format(fmt);
					d.SampleDesc.Count = 1;
					d.Usage = D3D11_USAGE_STAGING;
					d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;

					ComPtr<ID3D11Texture2D> t;
					if(FAILED(m_dev->CreateTexture2D(&d, nullptr, &t))) return nullptr;

					texture_desc desc;
					desc.fmt = fmt;
					desc.width = width;
					desc.height = height;
					return std::make_unique<readback_impl>(*this, desc, std::move(t));
				}

				const uint8_t* readback_impl::map(uint32_t& pitch)
				{
					D3D11_MAPPED_SUBRESOURCE m{};
					if(FAILED(m_owner.ctx()->Map(m_texture.Get(), 0, D3D11_MAP_READ, 0, &m))) return nullptr;

					pitch = m.RowPitch;
					return static_cast<const uint8_t*>(m.pData);
				}

				void readback_impl::unmap()
				{
					m_owner.ctx()->Unmap(m_texture.Get(), 0);
				}

				const sampler* device_impl::get_sampler(const sampler_desc& desc)
				{
					const uint32_t key = sampler_key(desc);
					if(auto found = m_samplers.find(key); found != m_samplers.end()) return found->second.get();

					D3D11_SAMPLER_DESC d{};
					const bool all_linear = desc.min == filter::linear && desc.mag == filter::linear && desc.mip == filter::linear;
					if(desc.anisotropy > 1 && desc.mipmapped && all_linear)
					{
						d.Filter = D3D11_FILTER_ANISOTROPIC;
						d.MaxAnisotropy = desc.anisotropy;
					}
					else
					{
						const auto type = [](filter f)
						{
							return f == filter::linear ? D3D11_FILTER_TYPE_LINEAR : D3D11_FILTER_TYPE_POINT;
						};
						d.Filter =
							D3D11_ENCODE_BASIC_FILTER(type(desc.min), type(desc.mag), type(desc.mip), D3D11_FILTER_REDUCTION_TYPE_STANDARD);
						d.MaxAnisotropy = 1;
					}

					const auto mode = [](address a)
					{
						return a == address::wrap ? D3D11_TEXTURE_ADDRESS_WRAP : D3D11_TEXTURE_ADDRESS_CLAMP;
					};
					d.AddressU = mode(desc.u);
					d.AddressV = mode(desc.v);
					d.AddressW = mode(desc.w);
					d.ComparisonFunc = D3D11_COMPARISON_NEVER;
					d.MinLOD = 0.0f;
					d.MaxLOD = desc.mipmapped ? D3D11_FLOAT32_MAX : 0.0f;

					ComPtr<ID3D11SamplerState> s;
					m_dev->CreateSamplerState(&d, &s);

					auto made = std::make_unique<sampler_impl>(desc, std::move(s));
					const sampler* out = made.get();
					m_samplers[key] = std::move(made);
					return out;
				}

				std::unique_ptr<shader> device_impl::create_shader(const shader_desc& desc, std::string& error)
				{
					ComPtr<ID3D11VertexShader> vs;
					ComPtr<ID3D11PixelShader> ps;
					if(FAILED(m_dev->CreateVertexShader(desc.vs.data(), desc.vs.size(), nullptr, &vs)) ||
					   FAILED(m_dev->CreatePixelShader(desc.ps.data(), desc.ps.size(), nullptr, &ps)))
					{
						error = "Direct3D 11 refused the shader code";
						return nullptr;
					}

					return std::make_unique<shader_impl>(desc, std::move(vs), std::move(ps));
				}

				void device_impl::forget_shader(const shader* s)
				{
					m_cmd->forget(s);
					std::erase_if(m_pipelines, [&](const auto& p) { return key_has_shader(p.first, s); });

					m_cmd->invalidate();
				}

				const pipeline* device_impl::get_pipeline(const pipeline_desc& desc)
				{
					std::string key = pipeline_key(desc);
					if(auto found = m_pipelines.find(key); found != m_pipelines.end()) return found->second.get();

					auto p = std::make_unique<pipeline_impl>(desc);
					const auto* program = static_cast<const shader_impl*>(desc.program);
					bool ok = program != nullptr;

					// the inputs: from the streams by location, the rest from the (0, 0, 0, 1) buffer after them
					std::vector<D3D11_INPUT_ELEMENT_DESC> elements;
					if(ok)
						for(const shader_input& input : program->desc().inputs)
						{
							D3D11_INPUT_ELEMENT_DESC e{};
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
										e.InputSlotClass = instanced ? D3D11_INPUT_PER_INSTANCE_DATA : D3D11_INPUT_PER_VERTEX_DATA;
										e.InstanceDataStepRate = instanced ? 1 : 0;

										found = true;
										break;
									}

							if(!found)
							{
								e.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
								e.InputSlot = static_cast<UINT>(desc.streams.size());
								e.InputSlotClass = D3D11_INPUT_PER_VERTEX_DATA;

								p->needs_zero = true;
							}

							elements.push_back(e);
						}

					if(ok && !elements.empty())
						ok = SUCCEEDED(m_dev->CreateInputLayout(elements.data(), static_cast<UINT>(elements.size()),
						                                        program->desc().vs.data(), program->desc().vs.size(), &p->layout));

					D3D11_RASTERIZER_DESC rd{};
					rd.FillMode = desc.wireframe ? D3D11_FILL_WIREFRAME : D3D11_FILL_SOLID;
					rd.CullMode = desc.cull_back ? D3D11_CULL_BACK : D3D11_CULL_NONE;
					rd.FrontCounterClockwise = FALSE;
					rd.DepthClipEnable = desc.depth_clip ? TRUE : FALSE;
					rd.ScissorEnable = desc.scissor ? TRUE : FALSE;
					rd.MultisampleEnable = TRUE;

					ok = ok && SUCCEEDED(m_dev->CreateRasterizerState(&rd, &p->rasterizer));

					D3D11_DEPTH_STENCIL_DESC dd{};
					dd.DepthEnable = desc.depth_test ? TRUE : FALSE;
					dd.DepthWriteMask = desc.depth_write ? D3D11_DEPTH_WRITE_MASK_ALL : D3D11_DEPTH_WRITE_MASK_ZERO;
					dd.DepthFunc = compare_of(desc.depth_compare);

					ok = ok && SUCCEEDED(m_dev->CreateDepthStencilState(&dd, &p->depth));

					D3D11_BLEND_DESC bd{};
					bd.AlphaToCoverageEnable = desc.blend.alpha_to_coverage && desc.samples > 1 ? TRUE : FALSE;

					D3D11_RENDER_TARGET_BLEND_DESC& t = bd.RenderTarget[0];
					t.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;

					const D3D11_BLEND_OP ops[] = {D3D11_BLEND_OP_ADD, D3D11_BLEND_OP_MIN, D3D11_BLEND_OP_MAX};
					t.BlendOp = ops[static_cast<int>(desc.blend.op)];
					t.BlendOpAlpha = t.BlendOp;

					t.BlendEnable = desc.blend.enabled ? TRUE : FALSE;
					t.SrcBlend = blend_of(desc.blend.src);
					t.DestBlend = blend_of(desc.blend.dst);
					t.SrcBlendAlpha = blend_of(desc.blend.src_alpha);
					t.DestBlendAlpha = blend_of(desc.blend.dst_alpha);

					ok = ok && SUCCEEDED(m_dev->CreateBlendState(&bd, &p->blend));

					p->topology = desc.prim == topology::triangle_strip ? D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP
					                                                    : D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
					p->depth_writes = desc.depth_test && desc.depth_write;

					pipeline_impl* out = ok ? p.get() : nullptr;
					// (a refused one is kept as null, so it is tried once)
					m_pipelines[std::move(key)] = ok ? std::move(p) : nullptr;
					return out;
				}

				std::unique_ptr<swap_chain> device_impl::create_swap_chain(HWND window, uint32_t width, uint32_t height,
				                                                           const swap_chain_options& options)
				{
					d3d11::surface_options so;
					so.composition = false;
					so.discard = true; // every frame is copied in whole
					so.allow_tearing = options.vsync_off_tears;
					so.buffers = options.buffers;

					auto s = d3d11::surface::create(m_device, window, static_cast<int>(width), static_cast<int>(height), so);
					if(!s) return nullptr;

					return std::make_unique<swap_chain_impl>(*this, std::move(s));
				}

				void device_impl::wait_idle()
				{
					m_ctx->Flush();
				}

				// A ring of 3 frames: a frame's timestamps (and its disjoint query) are read 3 frames later, long finished by then.
				void device_impl::timers_new_frame(bool enabled)
				{
					if(m_disjoint_open[timer_ring])
					{
						m_ctx->End(m_disjoint[timer_ring].Get());
						m_disjoint_open[timer_ring] = false;
					}

					timers_on = enabled;
					if(!enabled) return;

					timer_ring = (timer_ring + 1) % 3;
					const int slot = timer_ring;

					D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj{};
					const bool have_disjoint =
						m_disjoint[slot] &&
						m_ctx->GetData(m_disjoint[slot].Get(), &dj, sizeof(dj), D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK && !dj.Disjoint &&
						dj.Frequency > 0;

					for(int i = 0; i < k_timers; ++i)
					{
						if(!timer_used[i][slot])
						{
							m_timer_ms[i] = 0.0f;
							continue;
						}

						timer_used[i][slot] = false;

						UINT64 t0 = 0;
						UINT64 t1 = 0;
						if(have_disjoint &&
						   m_ctx->GetData(timer_queries[i][slot][0].Get(), &t0, sizeof(t0), D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK &&
						   m_ctx->GetData(timer_queries[i][slot][1].Get(), &t1, sizeof(t1), D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK &&
						   t1 >= t0)
							m_timer_ms[i] = static_cast<float>(static_cast<double>(t1 - t0) * 1000.0 / static_cast<double>(dj.Frequency));
						else
							m_timer_ms[i] = 0.0f;
					}

					if(!m_disjoint[slot])
					{
						const D3D11_QUERY_DESC qd{D3D11_QUERY_TIMESTAMP_DISJOINT, 0};
						m_dev->CreateQuery(&qd, &m_disjoint[slot]);
					}

					if(m_disjoint[slot])
					{
						m_ctx->Begin(m_disjoint[slot].Get());
						m_disjoint_open[slot] = true;
					}
				}

				std::vector<std::string> device_impl::debug_messages()
				{
					std::vector<std::string> out;
					if(!m_info) return out;

					const UINT64 count = m_info->GetNumStoredMessages();
					std::vector<char> bytes;
					for(UINT64 i = 0; i < count; ++i)
					{
						SIZE_T size = 0;
						if(FAILED(m_info->GetMessage(i, nullptr, &size)) || size == 0) continue;

						bytes.resize(size);
						auto* message = reinterpret_cast<D3D11_MESSAGE*>(bytes.data());
						if(FAILED(m_info->GetMessage(i, message, &size)) || message->Severity > D3D11_MESSAGE_SEVERITY_WARNING) continue;

						std::string text(message->pDescription, message->DescriptionByteLength ? message->DescriptionByteLength - 1 : 0);
						if(m_seen.size() >= 200 || std::find(m_seen.begin(), m_seen.end(), text) != m_seen.end()) continue;

						m_seen.push_back(text);
						out.push_back((message->Severity == D3D11_MESSAGE_SEVERITY_WARNING ? "warning: " : "error: ") + text);
					}

					m_info->ClearStoredMessages();
					return out;
				}

				bool swap_chain_impl::resize(uint32_t width, uint32_t height)
				{
					m_rtv.Reset();
					m_back = nullptr;

					ID3D11DeviceContext* ctx = m_owner.ctx();
					ctx->OMSetRenderTargets(0, nullptr, nullptr);
					m_owner.commands_of().invalidate();

					ctx->Flush();

					return m_surface->resize(static_cast<int>(width), static_cast<int>(height));
				}

				void swap_chain_impl::copy_from(texture& frame, bool flip_rows)
				{
					ID3D11Texture2D* back = m_surface->back_buffer();
					if(!back) return;

					if(back != m_back)
					{
						m_rtv.Reset();
						m_back = back;
						m_owner.dev()->CreateRenderTargetView(back, nullptr, &m_rtv);
					}

					ID3D11ShaderResourceView* srv = static_cast<texture_impl&>(frame).srv();
					if(!m_rtv || !srv) return;

					ID3D11DeviceContext* ctx = m_owner.ctx();
					ID3D11ShaderResourceView* none = nullptr;
					ctx->PSSetShaderResources(0, 1, &none);

					ID3D11RenderTargetView* rtv = m_rtv.Get();
					ctx->OMSetRenderTargets(1, &rtv, nullptr);

					const D3D11_VIEWPORT vp{0.0f, 0.0f, static_cast<float>(m_surface->width()), static_cast<float>(m_surface->height()),
					                        0.0f, 1.0f};
					ctx->RSSetViewports(1, &vp);
					ctx->RSSetState(m_owner.plain_rs.Get());

					ctx->OMSetDepthStencilState(m_owner.off_ds.Get(), 0);
					const float factor[4] = {0, 0, 0, 0};
					ctx->OMSetBlendState(m_owner.opaque_bs.Get(), factor, 0xFFFFFFFF);

					ctx->IASetInputLayout(nullptr);
					ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

					ctx->VSSetShader(m_owner.fullscreen_vs.Get(), nullptr, 0);
					ctx->PSSetShader(flip_rows ? m_owner.copy_flip_ps.Get() : m_owner.copy_ps.Get(), nullptr, 0);
					ctx->PSSetShaderResources(0, 1, &srv);

					ctx->Draw(3, 0);

					ctx->PSSetShaderResources(0, 1, &none);
					ctx->OMSetRenderTargets(0, nullptr, nullptr); // (a resize needs the back buffer free)
					m_owner.commands_of().invalidate();
				}

				present_result swap_chain_impl::present(bool vsync)
				{
					const present_result r = m_surface->present(vsync ? 1 : 0);
					m_back = nullptr; // (FLIP_DISCARD: the next frame's back buffer is another)
					m_rtv.Reset();

					if(r == present_result::lost) m_owner.set_lost();

					return r;
				}
			} // namespace d11

			std::unique_ptr<device> adopt_d3d11(std::shared_ptr<d3d11::device> d)
			{
				if(!d) return nullptr;

				return std::make_unique<d11::device_impl>(std::move(d));
			}

			std::unique_ptr<device> create_d3d11(const device_options& o)
			{
				d3d11::device::options dopt;
				dopt.adapter_luid = o.adapter_luid;
				dopt.choice = o.choice;
				dopt.force_warp = o.force_warp;
				dopt.max_frame_latency = o.frame_latency;

				auto d = d3d11::device::create(dopt);
				if(!d) return nullptr;

				return std::make_unique<d11::device_impl>(std::move(d));
			}
		} // namespace gpu
	} // namespace display
} // namespace yurba
