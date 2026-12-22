// Called from display_test.cpp.
#include <yurba/display/d3d11.h>
#include <yurba/display/gpu/device.h>
#include <yurba/display/window.h>

#include "display_test_rhi_spirv.h"

#include <d3d11_4.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>

using namespace yurba::display;

// display_test.cpp's
void gpu_check(bool ok, const char* what);

namespace
{
	std::string g_api;

	void check(bool ok, const char* what)
	{
		gpu_check(ok, (g_api + ": " + what).c_str());
	}

	std::vector<uint8_t> hlsl(const char* source, const char* target)
	{
		Microsoft::WRL::ComPtr<ID3DBlob> code;
		Microsoft::WRL::ComPtr<ID3DBlob> errors;
		if(FAILED(D3DCompile(source, std::strlen(source), nullptr, nullptr, nullptr, "main", target, 0, 0, &code, &errors)))
		{
			if(errors) std::printf("%s\n", static_cast<const char*>(errors->GetBufferPointer()));
			return {};
		}

		const auto* p = static_cast<const uint8_t*>(code->GetBufferPointer());
		return {p, p + code->GetBufferSize()};
	}

	// position (location 0) and colour (location 1), times the colour in b2
	const char* k_solid_vs = R"(
struct I { float3 pos : POSITION; float4 col : COLOR; };
struct O { float4 pos : SV_Position; float4 col : COLOR; };
O main(I i) { O o; o.pos = float4(i.pos, 1.0); o.col = i.col; return o; }
)";
	const char* k_solid_ps = R"(
cbuffer C : register(b2) { float4 tint; };
float4 main(float4 pos : SV_Position, float4 col : COLOR) : SV_Target { return col * tint; }
)";
	// t3 through sampler slot 0, at the texture's centre
	const char* k_sample_ps = R"(
Texture2D t : register(t3);
SamplerState s : register(s0);
float4 main(float4 pos : SV_Position, float4 col : COLOR) : SV_Target { return t.Sample(s, float2(0.25, 0.25)); }
)";

	template<size_t N>
	std::vector<uint8_t> spirv(const uint32_t (&words)[N])
	{
		const auto* p = reinterpret_cast<const uint8_t*>(words);
		return {p, p + sizeof(words)};
	}

	struct vertex
	{
			float x;
			float y;
			float z;
			float r;
			float g;
			float b;
			float a;
	};

	uint32_t pixel(gpu::commands& c, gpu::texture& t, uint32_t x, uint32_t y)
	{
		uint32_t out = 0;
		c.read_texture(t, 0, {x, y, 0, 1, 1, 1}, &out);
		return out;
	}

	// a texture of a Direct3D 11 device on the same GPU: read, drawn into, given back
	void shared_texture(gpu::device& dev)
	{
		using Microsoft::WRL::ComPtr;

		d3d11::device::options o;
		o.adapter_luid = dev.adapter_luid();
		auto d3d = d3d11::device::create(o);

		ComPtr<ID3D11Device5> d5;
		ComPtr<ID3D11DeviceContext4> ctx;
		if(!d3d || FAILED(d3d->d3d()->QueryInterface(IID_PPV_ARGS(&d5))) || FAILED(d3d->context()->QueryInterface(IID_PPV_ARGS(&ctx))))
			return;

		D3D11_TEXTURE2D_DESC t{};
		t.Width = t.Height = 4;
		t.MipLevels = t.ArraySize = 1;
		t.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
		t.SampleDesc.Count = 1;
		t.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
		t.MiscFlags = D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_NTHANDLE;

		uint32_t px[16];
		std::fill(px, px + 16, 0xff102030u);
		const D3D11_SUBRESOURCE_DATA init{px, 16, 0};

		ComPtr<ID3D11Texture2D> tex;
		ComPtr<ID3D11Fence> f;
		ComPtr<IDXGIResource1> res;
		HANDLE tex_handle = nullptr;
		HANDLE fence_handle = nullptr;
		check(
			SUCCEEDED(d5->CreateTexture2D(&t, &init, &tex)) && SUCCEEDED(tex.As(&res)) &&
				SUCCEEDED(res->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, nullptr, &tex_handle)) &&
				SUCCEEDED(d5->CreateFence(0, D3D11_FENCE_FLAG_SHARED, IID_PPV_ARGS(&f))) &&
				SUCCEEDED(f->CreateSharedHandle(nullptr, GENERIC_ALL, nullptr, &fence_handle)),
			"a Direct3D 11 texture and fence to share");
		if(!tex_handle || !fence_handle) return;

		gpu::texture_desc td;
		td.fmt = gpu::format::bgra8_unorm;
		td.width = td.height = 4;
		td.usage = gpu::texture_sampled | gpu::texture_render_target;

		auto opened = dev.open_texture(tex_handle, td);
		auto fence = dev.open_fence(fence_handle);

		CloseHandle(tex_handle);
		CloseHandle(fence_handle);

		check(opened && fence, "open_texture, open_fence");
		if(!opened || !fence) return;

		ctx->Signal(f.Get(), 1);
		ctx->Flush();
		dev.acquire(*opened, *fence, 1);
		check(pixel(dev.cmd(), *opened, 2, 2) == 0xff102030u, "what Direct3D 11 wrote");

		gpu::targets to;
		to.color[0] = {opened.get()};
		to.count = 1;
		dev.cmd().set_targets(to);

		const float red[4] = {1, 0, 0, 1};
		dev.cmd().clear(red, 1.0f, nullptr);

		dev.release(*opened, *fence, 2);
		ctx->Wait(f.Get(), 2);

		t.BindFlags = t.MiscFlags = 0;
		t.Usage = D3D11_USAGE_STAGING;
		t.CPUAccessFlags = D3D11_CPU_ACCESS_READ;

		ComPtr<ID3D11Texture2D> staging;
		d5->CreateTexture2D(&t, nullptr, &staging);
		ctx->CopyResource(staging.Get(), tex.Get());

		D3D11_MAPPED_SUBRESOURCE m{};
		check(SUCCEEDED(ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &m)) && *static_cast<const uint32_t*>(m.pData) == 0xffff0000u,
		      "what Direct3D 11 sees after release");

		// handed back with the frame: the fence moves once the frame is sent
		dev.acquire(*opened, *fence, 2);
		dev.release(*opened, *fence, 3, false);
		dev.next_frame();

		ComPtr<ID3D11Fence> seen = f;
		for(int i = 0; i < 200 && seen->GetCompletedValue() < 3; ++i)
			Sleep(5);

		check(seen->GetCompletedValue() == 3 && fence->value() == 3, "released with the frame");
	}

	// things written again or let go while draws with them are on their way, on a device with the least room for a frame
	void changing_things(gpu::api a)
	{
		const bool vulkan = a == gpu::api::vulkan;
		gpu::device_options o;
		o.frame_draws = 1;
		auto dev = gpu::device::create(a, o);
		if(!dev) return check(false, "a device with little room");

		gpu::commands& c = dev->cmd();

		gpu::texture_desc td;
		td.width = td.height = 4;
		td.usage = gpu::texture_sampled | gpu::texture_render_target;
		auto target = dev->create_texture(td);

		gpu::shader_desc sd;
		sd.vs = vulkan ? spirv(k_solid_vs_spirv) : hlsl(k_solid_vs, "vs_5_0");
		sd.ps = vulkan ? spirv(k_solid_ps_spirv) : hlsl(k_solid_ps, "ps_5_0");
		sd.inputs = {{0, "POSITION", 0, 0}, {1, "COLOR", 0, 1}};
		sd.fragment.constants = {2};
		sd.fragment.constant_sizes = {16};

		std::string error;
		auto solid = dev->create_shader(sd, error);

		const vertex blue[3] = {{-1, -1, 0.5f, 0, 0, 1, 1}, {-1, 3, 0.5f, 0, 0, 1, 1}, {3, -1, 0.5f, 0, 0, 1, 1}};
		const vertex green[3] = {{-1, -1, 0.5f, 0, 1, 0, 1}, {-1, 3, 0.5f, 0, 1, 0, 1}, {3, -1, 0.5f, 0, 1, 0, 1}};
		auto vb = dev->create_buffer({sizeof(blue), gpu::buffer_vertex}, blue);
		if(!target || !solid || !vb) return check(false, "a target, a shader and a buffer");

		gpu::pipeline_desc pd;
		pd.program = solid.get();
		pd.streams = {{sizeof(vertex), false, {{0, gpu::format::rgb32_float, 0}, {1, gpu::format::rgba32_float, 12}}}};
		pd.targets[0] = gpu::format::rgba8_unorm;
		pd.target_count = 1;

		gpu::targets tg;
		tg.color[0] = {target.get()};
		tg.count = 1;

		const float full[4] = {1, 1, 1, 1};

		c.set_targets(tg);
		c.set_viewport({0, 0, 4, 4});
		c.set_pipeline(dev->get_pipeline(pd));
		c.set_vertex_buffer(0, vb.get());
		c.set_constants(2, full, sizeof(full));

		// the same bytes twice, then a part of them
		c.write_buffer(*vb, 0, blue, sizeof(blue));
		c.write_buffer(*vb, 0, green, sizeof(green));
		c.write_buffer(*vb, sizeof(vertex), &green[1], sizeof(vertex));
		c.draw(3);
		check(pixel(c, *target, 1, 1) == 0xff00ff00u, "the last write to a buffer stays");

		// written in one submission, read in the next
		c.write_buffer(*vb, 0, blue, sizeof(blue));
		dev->submit();
		dev->next_frame();
		c.draw(3);
		check(pixel(c, *target, 1, 1) == 0xffff0000u, "a buffer written before a submit");

		// a buffer let go while it is set, on a stream the pipeline doesn't read
		auto gone = dev->create_buffer({sizeof(green), gpu::buffer_vertex}, green);
		c.set_vertex_buffer(1, gone.get());
		c.write_buffer(*vb, 0, green, sizeof(green));
		c.draw(3);
		gone.reset();
		c.state_changed();
		c.draw(3);
		check(pixel(c, *target, 1, 1) == 0xff00ff00u, "a draw after a set buffer was let go");

		// a shader let go right after a draw, and one whose pipeline was refused
		auto second = dev->create_shader(sd, error);
		gpu::shader_desc wrong_d = sd;
		wrong_d.inputs[1].semantic = "NOTHING";
		auto wrong = dev->create_shader(wrong_d, error);
		if(!second || !wrong) return check(false, "more shaders");

		gpu::pipeline_desc other = pd;
		other.program = wrong.get();
		const gpu::pipeline* refused = dev->get_pipeline(other);
		// (Vulkan goes by location, not by name)
		if(!vulkan) check(refused == nullptr, "a pipeline without an input's name is refused");
		dev->debug_messages();

		other.program = second.get();
		c.write_buffer(*vb, 0, blue, sizeof(blue));
		c.set_pipeline(dev->get_pipeline(other));
		c.draw(3);
		dev->forget_shader(second.get());
		second.reset();
		dev->forget_shader(wrong.get());
		wrong.reset();

		// nothing is set to draw with
		c.draw(3);
		check(pixel(c, *target, 1, 1) == 0xffff0000u, "a draw whose shader was let go");

		c.write_buffer(*vb, 0, green, sizeof(green));
		c.set_pipeline(dev->get_pipeline(pd));
		c.draw(3);
		check(pixel(c, *target, 1, 1) == 0xff00ff00u, "the other shaders stay");

		// the backend's own passes in a frame with any number of draws before them
		const uint32_t samples = dev->max_samples(gpu::format::d32_float, 4);
		if(samples >= 2)
		{
			gpu::texture_desc dd;
			dd.width = dd.height = 4;
			dd.fmt = gpu::format::d32_float;
			dd.usage = gpu::texture_depth | gpu::texture_sampled;
			auto plain = dev->create_texture(dd);
			dd.samples = samples;
			auto sampled = dev->create_texture(dd);

			gpu::shader_desc read_d = sd;
			read_d.ps = vulkan ? spirv(k_sample_ps_spirv) : hlsl(k_sample_ps, "ps_5_0");
			read_d.fragment = {};
			read_d.fragment.textures = {3};
			read_d.fragment.texture_shapes = {gpu::texture_shape::tex2d};
			read_d.fragment.sampler_units = {3};
			auto read = dev->create_shader(read_d, error);

			const uint32_t dot = 0xffffffffu;
			gpu::texture_desc pixel;
			pixel.width = pixel.height = 1;

			std::unique_ptr<gpu::texture> pictures[2] = {dev->create_texture(pixel, &dot, 4), dev->create_texture(pixel, &dot, 4)};
			if(!plain || !sampled || !read || !pictures[0] || !pictures[1]) return check(false, "depth textures and pictures");

			gpu::pipeline_desc reading = pd;
			reading.program = read.get();
			const gpu::pipeline* reading_p = dev->get_pipeline(reading);

			bool right = true;
			for(uint32_t draws = 60; draws <= 68; ++draws)
			{
				gpu::targets only_depth;
				only_depth.depth = {sampled.get()};
				const float z = draws / 128.0f;
				c.set_targets(only_depth);
				c.clear(full, z);
				dev->submit();
				dev->next_frame();

				c.set_targets(tg);
				c.set_pipeline(reading_p);
				for(uint32_t i = 0; i < draws; ++i)
				{
					c.set_texture(3, pictures[i % 2].get(), dev->get_sampler({}));
					c.draw(3);
				}

				c.resolve(*plain, *sampled);
				float got = 0;
				right = c.read_texture(*plain, 0, {1, 1, 0, 1, 1, 1}, &got) && got == z && right;
			}

			check(right, "a depth resolve wherever the frame's room ends");
		}

		dev->wait_idle();
		bool clean = !dev->lost();
		for(const std::string& m : dev->debug_messages())
			if(m.starts_with("error:"))
			{
				std::printf("  %s\n", m.c_str());
				clean = false;
			}

		check(clean, "changing things leaves no errors");
	}

	void run(gpu::api a)
	{
		g_api = gpu::api_name(a);
		auto dev = gpu::device::create(a);
		check(dev != nullptr, "device::create");
		if(!dev) return;

		check(dev->kind() == a && dev->native() && dev->adapter_luid() != 0 && !dev->adapter_name().empty(), "device parts");

		gpu::commands& c = dev->cmd();

		gpu::texture_desc td;
		td.width = td.height = 4;
		td.usage = gpu::texture_sampled | gpu::texture_render_target;
		auto target = dev->create_texture(td);
		check(target && target->native(), "render target");
		if(!target) return;

		gpu::targets tg;
		tg.color[0] = {target.get()};
		tg.count = 1;
		c.set_targets(tg);

		const float red[4] = {1, 0, 0, 1};
		c.clear(red, 1.0f);
		check(pixel(c, *target, 0, 0) == 0xff0000ffu && pixel(c, *target, 3, 3) == 0xff0000ffu, "clear");

		const float green[4] = {0, 1, 0, 1};
		const RECT inner{1, 1, 3, 3};
		c.clear(green, 1.0f, &inner);
		check(pixel(c, *target, 1, 2) == 0xff00ff00u && pixel(c, *target, 0, 0) == 0xff0000ffu && pixel(c, *target, 3, 1) == 0xff0000ffu,
		      "scissored clear");

		const bool vulkan = a == gpu::api::vulkan;

		gpu::shader_desc sd;
		sd.vs = vulkan ? spirv(k_solid_vs_spirv) : hlsl(k_solid_vs, "vs_5_0");
		sd.ps = vulkan ? spirv(k_solid_ps_spirv) : hlsl(k_solid_ps, "ps_5_0");
		sd.inputs = {{0, "POSITION", 0, 0}, {1, "COLOR", 0, 1}};
		sd.fragment.constants = {2};
		sd.fragment.constant_sizes = {16};

		std::string error;
		auto solid = dev->create_shader(sd, error);
		check(solid != nullptr, "shader");
		if(!solid) return;

		// one triangle over the whole target, blue at z 0.5
		const vertex tri[3] = {{-1, -1, 0.5f, 0, 0, 1, 1}, {-1, 3, 0.5f, 0, 0, 1, 1}, {3, -1, 0.5f, 0, 0, 1, 1}};
		auto vb = dev->create_buffer({sizeof(tri), gpu::buffer_vertex}, tri);
		check(vb != nullptr, "vertex buffer");

		gpu::pipeline_desc pd;
		pd.program = solid.get();
		pd.streams = {{sizeof(vertex), false, {{0, gpu::format::rgb32_float, 0}, {1, gpu::format::rgba32_float, 12}}}};
		pd.targets[0] = gpu::format::rgba8_unorm;
		pd.target_count = 1;

		const gpu::pipeline* solid_p = dev->get_pipeline(pd);
		check(solid_p && dev->get_pipeline(pd) == solid_p, "pipeline, kept");

		const float full[4] = {1, 1, 1, 1};
		c.set_viewport({0, 0, 4, 4});
		c.set_pipeline(solid_p);
		c.set_vertex_buffer(0, vb.get());
		c.set_constants(2, full, sizeof(full));
		c.draw(3);
		check(pixel(c, *target, 2, 2) == 0xffff0000u, "draw");

		// a constant changed after a draw: the draw kept the old one
		const float half[4] = {1, 1, 1, 0.5f};
		c.set_constants(2, half, sizeof(half));
		c.draw(3);

		const uint32_t halved = pixel(c, *target, 0, 0);
		check(halved >> 24 >= 0x7e && halved >> 24 <= 0x81 && (halved & 0xff0000) == 0xff0000, "constants");

		// colour not in the stream: (0, 0, 0, 1)
		gpu::pipeline_desc no_color = pd;
		no_color.streams = {{sizeof(vertex), false, {{0, gpu::format::rgb32_float, 0}}}};
		c.set_pipeline(dev->get_pipeline(no_color));
		c.set_constants(2, full, sizeof(full));
		c.draw(3);
		check(pixel(c, *target, 1, 1) == 0xff000000u, "missing input reads (0, 0, 0, 1)");

		// blending: half-transparent blue over black
		gpu::pipeline_desc blended = pd;
		blended.blend = {true, gpu::blend_factor::src_alpha, gpu::blend_factor::inv_src_alpha, gpu::blend_factor::one,
		                 gpu::blend_factor::inv_src_alpha};
		c.set_pipeline(dev->get_pipeline(blended));
		c.set_constants(2, half, sizeof(half));
		c.draw(3);

		const uint32_t mixed = pixel(c, *target, 1, 1);
		check(((mixed >> 16) & 0xff) >= 0x7e && ((mixed >> 16) & 0xff) <= 0x81 && (mixed & 0xffff) == 0, "blend");

		// depth: green at 0.5 stays in front of red at 0.7
		gpu::texture_desc dd;
		dd.width = dd.height = 4;
		dd.fmt = gpu::format::d32_float;
		dd.usage = gpu::texture_depth | gpu::texture_sampled;
		auto depth = dev->create_texture(dd);
		check(depth != nullptr, "depth texture");
		if(depth)
		{
			tg.depth = {depth.get()};
			c.set_targets(tg);
			c.clear(red, 1.0f);

			gpu::pipeline_desc tested = pd;
			tested.depth_test = tested.depth_write = true;
			tested.depth_format = gpu::format::d32_float;
			c.set_pipeline(dev->get_pipeline(tested));

			const float only_green[4] = {0, 1, 0, 1};
			const vertex far_tri[3] = {{-1, -1, 0.7f, 1, 1, 1, 1}, {-1, 3, 0.7f, 1, 1, 1, 1}, {3, -1, 0.7f, 1, 1, 1, 1}};
			auto far_vb = dev->create_buffer({sizeof(far_tri), gpu::buffer_vertex}, far_tri);
			const vertex near_tri[3] = {{-1, -1, 0.5f, 1, 1, 1, 1}, {-1, 3, 0.5f, 1, 1, 1, 1}, {3, -1, 0.5f, 1, 1, 1, 1}};

			c.write_buffer(*vb, 0, near_tri, sizeof(near_tri));
			c.set_vertex_buffer(0, vb.get());
			c.set_constants(2, only_green, sizeof(only_green));
			c.draw(3);
			c.set_vertex_buffer(0, far_vb.get());
			c.set_constants(2, red, sizeof(red));
			c.draw(3);
			check(pixel(c, *target, 2, 1) == 0xff00ff00u, "depth test");

			uint32_t d = 0;
			float z = 0;
			check(c.read_texture(*depth, 0, {0, 0, 0, 1, 1, 1}, &d) && (std::memcpy(&z, &d, 4), z > 0.49f && z < 0.51f), "read depth");

			tg.depth = {};
			c.set_targets(tg);
			c.write_buffer(*vb, 0, tri, sizeof(tri));
		}

		// sampling: a 2x2 picture on unit 3, its sampler from slot 0
		gpu::texture_desc pic_d;
		pic_d.width = pic_d.height = 2;

		auto pic = dev->create_texture(pic_d);
		const uint32_t pic_pixels[4] = {0xff123456u, 0xff000000u, 0xff000000u, 0xff000000u};
		c.write_texture(*pic, 0, 0, {0, 0, 0, 2, 2, 1}, pic_pixels, 8);

		gpu::shader_desc sampled_d = sd;
		sampled_d.ps = vulkan ? spirv(k_sample_ps_spirv) : hlsl(k_sample_ps, "ps_5_0");
		sampled_d.fragment = {};
		sampled_d.fragment.textures = {3};
		sampled_d.fragment.texture_shapes = {gpu::texture_shape::tex2d};
		sampled_d.fragment.sampler_units = {3};
		auto sampled = dev->create_shader(sampled_d, error);

		gpu::pipeline_desc sp = pd;
		sp.program = sampled.get();

		gpu::sampler_desc nearest;
		nearest.min = nearest.mag = gpu::filter::nearest;

		c.set_pipeline(dev->get_pipeline(sp));
		c.set_vertex_buffer(0, vb.get());
		c.set_texture(3, pic.get(), dev->get_sampler(nearest));
		c.draw(3);
		check(pixel(c, *target, 3, 0) == 0xff123456u, "sample a texture");
		check(dev->get_sampler(nearest) == dev->get_sampler(nearest), "samplers kept");

		// the target sampled while drawn into reads nothing
		c.set_texture(3, target.get(), dev->get_sampler(nearest));
		c.draw(3);
		check(pixel(c, *target, 0, 0) == 0u, "own target reads nothing");

		gpu::texture_desc mip_d;
		mip_d.width = mip_d.height = 8;
		mip_d.levels = 0;
		auto mipped = dev->create_texture(mip_d);
		check(mipped && mipped->desc().levels == 4u, "full mip chain");

		// multisampling
		const uint32_t samples = dev->max_samples(gpu::format::rgba8_unorm, 4);
		check(samples >= 2, "multisampling");
		if(samples >= 2)
		{
			gpu::texture_desc ms = td;
			ms.samples = samples;
			ms.usage = gpu::texture_render_target;
			auto ms_target = dev->create_texture(ms);

			gpu::targets mt;
			mt.color[0] = {ms_target.get()};
			mt.count = 1;
			c.set_targets(mt);
			c.clear(green, 1.0f);
			c.resolve(*target, *ms_target);
			check(pixel(c, *target, 2, 3) == 0xff00ff00u, "resolve");

			gpu::texture_desc msd = dd;
			msd.samples = samples;
			auto ms_depth = dev->create_texture(msd);
			auto plain_depth = dev->create_texture(dd);
			mt.depth = {ms_depth.get()};
			c.set_targets(mt);
			c.clear(green, 0.25f);

			const RECT left{0, 0, 2, 4};
			c.clear(green, 0.75f, &left);
			c.resolve(*plain_depth, *ms_depth);

			const auto depth_at = [&](uint32_t x)
			{
				float z = 0;
				return c.read_texture(*plain_depth, 0, {x, 1, 0, 1, 1, 1}, &z) ? z : -1.0f;
			};

			check(depth_at(1) == 0.75f && depth_at(3) == 0.25f, "depth resolve");
		}

		// a piece of one texture in another, and read back
		{
			gpu::texture_desc cd = td;
			cd.width = cd.height = 4;

			auto from = dev->create_texture(cd);
			auto to = dev->create_texture(cd);

			uint32_t px[16];
			for(uint32_t i = 0; i < 16; ++i)
				px[i] = 0xff000000u + i;

			const uint32_t none[16] = {};
			c.write_texture(*from, 0, 0, {0, 0, 0, 4, 4, 1}, px, 16);
			c.write_texture(*to, 0, 0, {0, 0, 0, 4, 4, 1}, none, 16);
			c.copy_texture(*to, 2, 1, *from, {1, 2, 0, 2, 2, 1});
			check(pixel(c, *to, 2, 1) == px[9] && pixel(c, *to, 3, 2) == px[14] && pixel(c, *to, 1, 1) == 0, "copy_texture");

			auto back = dev->create_readback(td.fmt, 4, 4);
			check(back != nullptr, "create_readback");
			if(back)
			{
				c.copy_texture(*back, 1, 1, *from, {0, 0, 0, 3, 3, 1});
				uint32_t pitch = 0;
				const uint8_t* p = back->map(pitch);

				const auto at = [&](uint32_t x, uint32_t y)
				{
					uint32_t v = 0;
					std::memcpy(&v, p + y * pitch + x * 4, 4);
					return v;
				};

				check(p && at(1, 1) == px[0] && at(3, 3) == px[10], "readback");
				if(p) back->unmap();
			}
		}

		if(dev->caps().open_textures) shared_texture(*dev);

		// a swap chain on a window, the size of its client area (Vulkan takes no other)
		auto w = window::create(window_options(), nullptr);
		const auto client = [&]
		{
			RECT r{};
			GetClientRect(w->hwnd(), &r);
			return r;
		};

		RECT area = w ? client() : RECT{};
		auto chain = w ? dev->create_swap_chain(w->hwnd(), area.right, area.bottom) : nullptr;
		check(chain && chain->width() == static_cast<uint32_t>(area.right), "swap chain");
		if(chain)
		{
			gpu::texture_desc fd = td;
			fd.width = chain->width();
			fd.height = chain->height();
			auto frame = dev->create_texture(fd);

			chain->copy_from(*frame, true);
			dev->submit();
			check(chain->present(false) == present_result::ok, "present");
			dev->next_frame();

			w->set_size(320, 200);
			area = client();
			check(chain->resize(area.right, area.bottom) && chain->width() == static_cast<uint32_t>(area.right) &&
			          chain->height() == static_cast<uint32_t>(area.bottom),
			      "swap chain resize");
		}

		dev->wait_idle();
		check(!dev->lost(), "not lost");

		changing_things(a);
	}
} // namespace

void test_rhi()
{
	run(gpu::api::d3d11);
	run(gpu::api::d3d12);
	run(gpu::api::vulkan);
}
