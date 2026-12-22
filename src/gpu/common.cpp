#include "common.h"

#include <algorithm>
#include <cstring>

namespace yurba
{
	namespace display
	{
		namespace gpu
		{
			const char* api_name(api a)
			{
				switch(a)
				{
				case api::d3d11:
					return "Direct3D 11";
				case api::d3d12:
					return "Direct3D 12";
				default:
					return "Vulkan";
				}
			}

			uint32_t format_bytes(format f)
			{
				switch(f)
				{
				case format::r8_unorm:
					return 1;
				case format::rg8_unorm:
				case format::r16_unorm:
					return 2;
				case format::rgba8_unorm:
				case format::bgra8_unorm:
				case format::r32_float:
				case format::d32_float:
					return 4;
				case format::rg32_float:
				case format::rgba16_float:
					return 8;
				case format::rgb32_float:
					return 12;
				case format::rgba32_float:
					return 16;
				default:
					return 0;
				}
			}

			DXGI_FORMAT dxgi_format(format f)
			{
				switch(f)
				{
				case format::r8_unorm:
					return DXGI_FORMAT_R8_UNORM;
				case format::rg8_unorm:
					return DXGI_FORMAT_R8G8_UNORM;
				case format::rgba8_unorm:
					return DXGI_FORMAT_R8G8B8A8_UNORM;
				case format::bgra8_unorm:
					return DXGI_FORMAT_B8G8R8A8_UNORM;
				case format::r16_unorm:
					return DXGI_FORMAT_R16_UNORM;
				case format::r32_float:
					return DXGI_FORMAT_R32_FLOAT;
				case format::rg32_float:
					return DXGI_FORMAT_R32G32_FLOAT;
				case format::rgb32_float:
					return DXGI_FORMAT_R32G32B32_FLOAT;
				case format::rgba16_float:
					return DXGI_FORMAT_R16G16B16A16_FLOAT;
				case format::rgba32_float:
					return DXGI_FORMAT_R32G32B32A32_FLOAT;
				case format::d32_float:
					return DXGI_FORMAT_D32_FLOAT;
				default:
					return DXGI_FORMAT_UNKNOWN;
				}
			}

			uint32_t full_levels(uint32_t width, uint32_t height, uint32_t depth)
			{
				uint32_t n = 1;
				for(uint32_t s = std::max(width, std::max(height, depth)); s > 1; s >>= 1)
					++n;

				return n;
			}

			namespace
			{
				template<class T>
				void put(std::string& out, const T& v)
				{
					out.append(reinterpret_cast<const char*>(&v), sizeof(v));
				}
			} // namespace

			std::string pipeline_key(const pipeline_desc& d)
			{
				std::string k;
				k.reserve(96);

				// first: key_has_shader reads it
				put(k, d.program);

				put(k, static_cast<uint8_t>(d.streams.size()));
				for(const vertex_stream& s : d.streams)
				{
					put(k, s.stride);
					put(k, s.per_instance);
					put(k, static_cast<uint8_t>(s.attributes.size()));
					for(const vertex_attribute& a : s.attributes)
					{
						put(k, a.location);
						put(k, a.fmt);
						put(k, a.offset);
					}
				}

				const uint8_t flags = (d.cull_back ? 1 : 0) | (d.wireframe ? 2 : 0) | (d.depth_clip ? 4 : 0) | (d.scissor ? 8 : 0) |
				                      (d.depth_test ? 16 : 0) | (d.depth_write ? 32 : 0) | (d.blend.enabled ? 64 : 0) |
				                      (d.blend.alpha_to_coverage ? 128 : 0);
				put(k, flags);
				put(k, d.prim);
				put(k, d.depth_compare);
				put(k, d.blend.src);
				put(k, d.blend.dst);
				put(k, d.blend.src_alpha);
				put(k, d.blend.dst_alpha);
				put(k, d.blend.op);
				put(k, d.target_count);
				for(uint32_t i = 0; i < d.target_count; ++i)
					put(k, d.targets[i]);

				put(k, d.depth_format);
				put(k, d.samples);
				return k;
			}

			bool key_has_shader(const std::string& key, const shader* s)
			{
				return key.size() >= sizeof(s) && std::memcmp(key.data(), &s, sizeof(s)) == 0;
			}

			uint32_t sampler_key(const sampler_desc& d)
			{
				return static_cast<uint32_t>(d.min) | static_cast<uint32_t>(d.mag) << 1 | static_cast<uint32_t>(d.mip) << 2 |
				       (d.mipmapped ? 1u : 0u) << 3 | static_cast<uint32_t>(d.u) << 4 | static_cast<uint32_t>(d.v) << 5 |
				       static_cast<uint32_t>(d.w) << 6 | static_cast<uint32_t>(d.anisotropy) << 8;
			}

			std::unique_ptr<device> device::create(api a, const device_options& o)
			{
				switch(a)
				{
				case api::d3d11:
					return create_d3d11(o);
				case api::d3d12:
					return create_d3d12(o);
				case api::vulkan:
					return create_vulkan(o);
				default:
					return nullptr;
				}
			}

			std::unique_ptr<device> device::adopt(std::shared_ptr<d3d11::device> d)
			{
				return adopt_d3d11(std::move(d));
			}
		} // namespace gpu
	} // namespace display
} // namespace yurba
