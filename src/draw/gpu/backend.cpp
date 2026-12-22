#include "backend.h"
#include "atlas.h"
#include "bitmap.h"

#include <atomic>
#include <cstddef>
#include <mutex>

#include "quad_ps.h"
#include "quad_vs.h"
#include "filter_ps.h"
#include "filter_vs.h"
#include "plain_ps.h"
#include "plain_vs.h"
#include "spirv/filter_ps.h"
#include "spirv/filter_vs.h"
#include "spirv/plain_ps.h"
#include "spirv/plain_vs.h"
#include "spirv/quad_ps.h"
#include "spirv/quad_vs.h"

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
					struct backend_slot
					{
							std::shared_ptr<backend> made;
							uint64_t generation = 0;
					};

					std::mutex g_backend_lock;
					// by API; never freed, since bitmaps may outlive any static
					backend_slot* const g_slots = new backend_slot[3];
					// APIs that couldn't run on the GPU
					std::atomic<bool> g_refused[3];

					// the program's device, under g_backend_lock
					host* const g_host = new host;
					std::atomic<bool> g_hosted{false};

					// these textures hold the backend they came from
					void let_go(const std::shared_ptr<backend>& b)
					{
						if(!b) return;

						draw::device_lock lock;
						b->atlas.reset();
						b->drop_spare();
					}

					// what drawing needs of a Direct3D 12 or Vulkan device
					dg::device_options draw_options()
					{
						dg::device_options o;
						o.frame_latency = k_frames;
						o.frame_draws = k_frame_draws;
						o.upload_block = 2u << 20;
						o.memory_block = 8u << 20;
						return o;
					}

					template<size_t A, size_t B, size_t C, size_t D>
					void set_code(dg::shader_desc& d, const dg::device& dev, const BYTE (&vs)[A], const BYTE (&ps)[B],
					              const uint32_t (&vs_spirv)[C], const uint32_t (&ps_spirv)[D])
					{
						if(dev.kind() == dg::api::vulkan)
						{
							const auto* v = reinterpret_cast<const uint8_t*>(vs_spirv);
							const auto* p = reinterpret_cast<const uint8_t*>(ps_spirv);
							d.vs.assign(v, v + sizeof(vs_spirv));
							d.ps.assign(p, p + sizeof(ps_spirv));
							return;
						}

						d.vs.assign(vs, vs + sizeof(vs));
						d.ps.assign(ps, ps + sizeof(ps));
					}
				} // namespace

				bool backend::make(uint64_t gen, dg::api api, ID3D11Device* d3d)
				{
					generation = gen;
					if(api == dg::api::d3d11)
					{
						ComPtr<ID3D11Device1> d3d1;
						ComPtr<ID3D11DeviceContext> ctx;
						d3d->GetImmediateContext(&ctx);
						if(FAILED(d3d->QueryInterface(IID_PPV_ARGS(&d3d1))) || FAILED(ctx.As(&context))) return false;

						const D3D_FEATURE_LEVEL level = d3d->GetFeatureLevel();
						if(FAILED(
							   d3d1->CreateDeviceContextState(0, &level, 1, D3D11_SDK_VERSION, __uuidof(ID3D11Device1), nullptr, &state)))
							return false;

						dev = dg::device::adopt(d3d11::device::adopt(d3d, {}, {}, 0));
					}
					else
					{
						dg::device_options o = draw_options();
						o.adapter_luid = shared::get().adapter_luid();
						o.force_warp = shared::get().is_warp();
						dev = dg::device::create(api, o);

						// video and swap chains made elsewhere come from Direct3D 11 on the same GPU
						if(dev && (dev->adapter_luid() != o.adapter_luid || !dev->caps().open_textures)) dev.reset();
					}

					return dev && make_quads();
				}

				bool backend::make(uint64_t gen, std::unique_ptr<dg::device> hosted)
				{
					generation = gen;
					dev = std::move(hosted);
					return dev && make_quads();
				}

				bool backend::make_quads()
				{
					dg::shader_desc sd;
					set_code(sd, *dev, k_quad_vs, k_quad_ps, k_quad_vs_spirv, k_quad_ps_spirv);

					static const char* names[] = {"RECT",   "XFORM",  "XLATE", "SHAPE", "COLOR", "PAINT",
					                              "PAINTX", "PAINTT", "CLIP",  "BOX",   "BOXRX", "BOXRY"};
					for(uint32_t i = 0; i < k_attributes; ++i)
						sd.inputs.push_back({i, names[i], 0, i});

					sd.vertex.constants = {0};
					sd.vertex.constant_sizes = {48};
					sd.fragment.constants = {0};
					sd.fragment.constant_sizes = {48};
					sd.fragment.textures = {0, 1, 2};
					sd.fragment.texture_shapes = {dg::texture_shape::tex2d, dg::texture_shape::tex2d, dg::texture_shape::tex2d};
					sd.fragment.sampler_units = {0};
					sd.name = "draw quads";

					std::string error;
					program = dev->create_shader(sd, error);
					if(!program) return false;

					dg::pipeline_desc pd;
					pd.program = program.get();

					dg::vertex_stream vs;
					vs.stride = sizeof(instance);
					vs.per_instance = true;
					for(uint32_t i = 0; i < k_attributes; ++i)
						vs.attributes.push_back({i, dg::format::rgba32_float, i * 16});

					pd.streams = {vs};
					pd.prim = dg::topology::triangle_strip;
					pd.targets[0] = dg::format::bgra8_unorm;
					pd.target_count = 1;
					copy = dev->get_pipeline(pd);

					pd.blend.enabled = true;
					pd.blend.src = pd.blend.src_alpha = dg::blend_factor::one;
					pd.blend.dst = dg::blend_factor::inv_src1_color;
					pd.blend.dst_alpha = dg::blend_factor::inv_src1_alpha;
					over = dev->get_pipeline(pd);

					pd.blend.dst = dg::blend_factor::one;
					pd.blend.dst_alpha = dg::blend_factor::one;
					add = dev->get_pipeline(pd);

					pd.blend.op = dg::blend_op::min;
					min = dev->get_pipeline(pd);
					pd.blend.op = dg::blend_op::max;
					max = dev->get_pipeline(pd);

					// the target times the source's alpha
					pd.blend.op = dg::blend_op::add;
					pd.blend.src = dg::blend_factor::zero;
					pd.blend.src_alpha = dg::blend_factor::zero;
					pd.blend.dst = dg::blend_factor::src_alpha;
					pd.blend.dst_alpha = dg::blend_factor::src_alpha;
					mask = dev->get_pipeline(pd);

					dg::sampler_desc smp;
					linear = dev->get_sampler(smp);
					smp.min = smp.mag = dg::filter::nearest;
					nearest = dev->get_sampler(smp);

					return over && copy && add && min && max && mask && make_plain() && make_filter();
				}

				bool backend::make_plain()
				{
					dg::shader_desc sd;
					set_code(sd, *dev, k_plain_vs, k_plain_ps, k_plain_vs_spirv, k_plain_ps_spirv);

					// the instance's attributes it reads
					static const struct
					{
							const char* name;
							uint32_t offset;
					} used[] = {{"RECT", offsetof(instance, rect)},
					            {"SHAPE", offsetof(instance, s)},
					            {"COLOR", offsetof(instance, color)},
					            {"PAINT", offsetof(instance, p0)}};

					dg::vertex_stream vs;
					vs.stride = sizeof(instance);
					vs.per_instance = true;
					for(uint32_t i = 0; i < 4; ++i)
					{
						sd.inputs.push_back({i, used[i].name, 0, i});
						vs.attributes.push_back({i, dg::format::rgba32_float, used[i].offset});
					}

					sd.vertex.constants = {0};
					sd.vertex.constant_sizes = {48};
					sd.fragment.textures = {0};
					sd.fragment.texture_shapes = {dg::texture_shape::tex2d};
					sd.fragment.sampler_units = {0};
					sd.name = "draw plain quads";

					std::string error;
					plain_program = dev->create_shader(sd, error);
					if(!plain_program) return false;

					dg::pipeline_desc pd;
					pd.program = plain_program.get();
					pd.streams = {vs};
					pd.prim = dg::topology::triangle_strip;
					pd.targets[0] = dg::format::bgra8_unorm;
					pd.target_count = 1;
					plain_copy = dev->get_pipeline(pd);

					pd.blend.enabled = true;
					pd.blend.src = pd.blend.src_alpha = dg::blend_factor::one;
					pd.blend.dst = pd.blend.dst_alpha = dg::blend_factor::inv_src_alpha;
					plain_over = dev->get_pipeline(pd);

					return plain_over && plain_copy;
				}

				bool backend::make_filter()
				{
					dg::shader_desc sd;
					set_code(sd, *dev, k_filter_vs, k_filter_ps, k_filter_vs_spirv, k_filter_ps_spirv);

					sd.vertex.constants = {0};
					sd.vertex.constant_sizes = {sizeof(filter_pass)};
					sd.fragment.constants = {0};
					sd.fragment.constant_sizes = {sizeof(filter_pass)};
					sd.fragment.textures = {0, 1};
					sd.fragment.texture_shapes = {dg::texture_shape::tex2d, dg::texture_shape::tex2d};
					sd.fragment.sampler_units = {0};
					sd.name = "draw filters";

					std::string error;
					filter_program = dev->create_shader(sd, error);
					if(!filter_program) return false;

					dg::pipeline_desc pd;
					pd.program = filter_program.get();
					pd.prim = dg::topology::triangle_strip;
					pd.targets[0] = dg::format::bgra8_unorm;
					pd.target_count = 1;
					filter = dev->get_pipeline(pd);

					return filter != nullptr;
				}

				std::shared_ptr<backend> current(dg::api api, uint64_t generation)
				{
					const host at = host_of(generation);
					const bool hosted = at.generation != 0;
					if(hosted) api = at.api;

					backend_slot& slot = g_slots[static_cast<size_t>(api)];
					{
						std::lock_guard<std::mutex> guard(g_backend_lock);
						if(slot.made && slot.generation == generation && slot.made->dev) return slot.made;
						if(slot.made && slot.generation == generation && (hosted || api == dg::api::d3d11)) return nullptr;
					}

					if(!hosted && api != dg::api::d3d11 && g_refused[static_cast<size_t>(api)]) return current(dg::api::d3d11, generation);

					draw::device_lock lock;

					// a context of a lost device draws nothing more
					if(generation != shared::get().generation()) return nullptr;

					uint64_t now = shared::get().generation();
					ComPtr<ID3D11Device> d3d;
					if(!hosted) d3d = shared::get().d3d_device(&now);
					if(now != generation) return nullptr;

					// another thread may have made it meanwhile
					{
						std::lock_guard<std::mutex> guard(g_backend_lock);
						if(slot.made && slot.generation == generation) return slot.made->dev ? slot.made : nullptr;
					}

					auto b = std::make_shared<backend>();
					if(hosted)
					{
						std::unique_ptr<dg::device> dev;
						{
							std::lock_guard<std::mutex> guard(g_backend_lock);
							if(g_host->generation == generation) dev = std::move(g_host->dev);
						}

						if(!b->make(generation, std::move(dev))) b->dev.reset();
					}
					else if(!d3d || !b->make(generation, api, d3d.Get()))
					{
						if(d3d && api != dg::api::d3d11)
						{
							g_refused[static_cast<size_t>(api)] = true;
							return current(dg::api::d3d11, generation);
						}

						b->dev.reset();
					}

					std::shared_ptr<backend> before = b;
					{
						std::lock_guard<std::mutex> guard(g_backend_lock);
						std::swap(slot.made, before);
						slot.generation = generation;
					}

					let_go(before);
					return b->dev ? b : nullptr;
				}

				host host_of(uint64_t generation)
				{
					host h;
					if(!g_hosted) return h;

					std::lock_guard<std::mutex> guard(g_backend_lock);
					if(g_host->generation != generation) return h;

					h.generation = generation;
					h.api = g_host->api;
					h.luid = g_host->luid;
					h.warp = g_host->warp;
					return h;
				}

				bool use_device(dg::device* program)
				{
					std::unique_ptr<dg::device> made = program ? program->share(draw_options()) : nullptr;
					if(!made && !g_hosted) return false;

					const bool hosted = made != nullptr;
					std::shared_ptr<backend> before[3];
					std::unique_ptr<dg::device> unused;
					{
						std::lock_guard<std::mutex> guard(g_backend_lock);

						// the next generation's, which device_lost() starts
						unused = std::move(g_host->dev);
						g_host->generation = hosted ? shared::get().generation() + 1 : 0;
						if(hosted)
						{
							g_host->api = made->kind();
							g_host->luid = made->adapter_luid();
							g_host->warp = made->warp();
							shared::get().prefer_adapter(g_host->luid);
						}

						g_host->dev = std::move(made);
						g_hosted = hosted;

						for(size_t i = 0; i < 3; ++i)
							std::swap(before[i], g_slots[i].made);
					}

					shared::get().device_lost(shared::get().generation());
					for(const std::shared_ptr<backend>& b : before)
						let_go(b);

					return hosted;
				}

				void premultiplied(const color& c, float opacity, float out[4])
				{
					const float a = c.a * opacity;
					out[0] = c.r * a;
					out[1] = c.g * a;
					out[2] = c.b * a;
					out[3] = a;
				}

				std::string stops_key(const std::vector<gradient_stop>& stops)
				{
					return std::string(reinterpret_cast<const char*>(stops.data()), stops.size() * sizeof(gradient_stop));
				}

				texture_ptr texture_of(image& i)
				{
					if(auto* b = dynamic_cast<gpu_bitmap*>(&i)) return b->texture();
					if(auto* r = dynamic_cast<gpu_recording*>(&i); r && r->pixels) return texture_of(*r->pixels);

					return nullptr;
				}
			} // namespace gpu_backend
		} // namespace draw
	} // namespace display
} // namespace yurba
