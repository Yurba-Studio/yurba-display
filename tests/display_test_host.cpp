// Called from display_test.cpp.
#include <yurba/display/draw.h>
#include <yurba/display/gpu/device.h>
#include <yurba/display/video.h>

#include "display_test_rhi_spirv.h"

#include <d3dcompiler.h>
#include <wrl/client.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using namespace yurba::display;

// display_test.cpp's
void gpu_check(bool ok, const char* what);

namespace
{
	std::string g_name;

	void check(bool ok, const char* what)
	{
		gpu_check(ok, ("draw on " + g_name + "'s device: " + what).c_str());
	}

	const char* k_vs = R"(
struct I { float3 pos : POSITION; float4 col : COLOR; };
struct O { float4 pos : SV_Position; float4 col : COLOR; };
O main(I i) { O o; o.pos = float4(i.pos, 1.0); o.col = i.col; return o; }
)";
	const char* k_ps = R"(
Texture2D t : register(t3);
SamplerState s : register(s0);
float4 main(float4 pos : SV_Position, float4 col : COLOR) : SV_Target { return t.Sample(s, float2(0.25, 0.25)); }
)";

	std::vector<uint8_t> hlsl(const char* source, const char* target)
	{
		Microsoft::WRL::ComPtr<ID3DBlob> code;
		Microsoft::WRL::ComPtr<ID3DBlob> errors;
		if(FAILED(D3DCompile(source, std::strlen(source), nullptr, nullptr, nullptr, "main", target, 0, 0, &code, &errors))) return {};

		const auto* p = static_cast<const uint8_t*>(code->GetBufferPointer());
		return {p, p + code->GetBufferSize()};
	}

	template<size_t N>
	std::vector<uint8_t> spirv(const uint32_t (&words)[N])
	{
		const auto* p = reinterpret_cast<const uint8_t*>(words);
		return {p, p + sizeof(words)};
	}

	// A program's side: draws what a texture shows into a target and reads it back.
	struct program
	{
			std::unique_ptr<gpu::device> dev;
			std::unique_ptr<gpu::texture> target;
			std::unique_ptr<gpu::shader> shader;
			std::unique_ptr<gpu::buffer> vertices;
			const gpu::pipeline* pipeline = nullptr;

			bool make(gpu::api a)
			{
				dev = gpu::device::create(a);
				if(!dev) return false;

				gpu::texture_desc td;
				td.width = td.height = 4;
				td.fmt = gpu::format::bgra8_unorm;
				td.usage = gpu::texture_sampled | gpu::texture_render_target;
				target = dev->create_texture(td);

				const bool vulkan = a == gpu::api::vulkan;

				gpu::shader_desc sd;
				sd.vs = vulkan ? spirv(k_solid_vs_spirv) : hlsl(k_vs, "vs_5_0");
				sd.ps = vulkan ? spirv(k_sample_ps_spirv) : hlsl(k_ps, "ps_5_0");
				sd.inputs = {{0, "POSITION", 0, 0}, {1, "COLOR", 0, 1}};
				sd.fragment.textures = {3};
				sd.fragment.texture_shapes = {gpu::texture_shape::tex2d};
				sd.fragment.sampler_units = {3};

				std::string error;
				shader = dev->create_shader(sd, error);

				const float tri[3][7] = {{-1, -1, 0.5f, 1, 1, 1, 1}, {-1, 3, 0.5f, 1, 1, 1, 1}, {3, -1, 0.5f, 1, 1, 1, 1}};
				vertices = dev->create_buffer({sizeof(tri), gpu::buffer_vertex}, tri);

				if(!target || !shader || !vertices) return false;

				gpu::pipeline_desc pd;
				pd.program = shader.get();
				pd.streams = {{28, false, {{0, gpu::format::rgb32_float, 0}, {1, gpu::format::rgba32_float, 12}}}};
				pd.targets[0] = gpu::format::bgra8_unorm;
				pd.target_count = 1;

				pipeline = dev->get_pipeline(pd);

				return pipeline != nullptr;
			}

			uint32_t shows(const gpu::texture* t)
			{
				gpu::commands& c = dev->cmd();
				gpu::targets to;
				to.color[0].tex = target.get();
				to.count = 1;

				c.set_targets(to);
				c.set_viewport({0, 0, 4, 4});
				c.set_pipeline(pipeline);
				c.set_vertex_buffer(0, vertices.get());
				c.set_texture(3, t, dev->get_sampler({}));
				c.draw(3);
				c.set_texture(3, nullptr, nullptr);

				uint32_t out = 0;
				c.read_texture(*target, 0, {1, 1, 0, 1, 1, 1}, &out);
				return out;
			}
	};

	draw::bitmap_ptr new_target(draw::context& c)
	{
		draw::bitmap_options o;
		o.target = true;
		return c.create_bitmap(64, 64, o);
	}

	bool fill(draw::context& c, draw::bitmap& b, uint32_t rgb)
	{
		c.set_target(&b);
		c.begin_draw();
		c.clear(draw::color::rgb(rgb));
		c.fill_rect({4.5f, 4.5f, 60, 60}, draw::paint::of(draw::color::rgb(rgb)));
		const bool ok = c.end_draw();
		c.set_target(nullptr);
		return ok;
	}

	// one thread draws pictures while the program samples them in frames of its own
	void two_threads(program& p)
	{
		constexpr uint32_t k_pictures = 200;
		const uint64_t generation = draw::device::get().generation();

		std::mutex lock;
		std::shared_ptr<gpu::texture> shown;
		std::atomic<bool> failed{false};
		std::atomic<bool> done{false};

		std::thread painter(
			[&]
			{
				draw::context& c = draw::device::get().thread_context();
				draw::bitmap_ptr b = new_target(c);
				for(uint32_t i = 1; i <= k_pictures && b; ++i)
				{
					// a new picture now and then, as after a change of size
					static thread_local std::unique_ptr<draw::shared_picture> picture;
					if(i % 50 == 1) picture = draw::device::get().create_shared_picture(64, 64);

					// what is drawn before the last of it never shows
					if(!picture || !fill(c, *b, 0xff00ff) || !fill(c, *b, i) || !picture->update(*b, {{0, 0, 64, 64}}))
					{
						failed = true;
						break;
					}

					std::lock_guard<std::mutex> guard(lock);
					shown = picture->texture();
					if(i == k_pictures) picture.reset();
				}

				failed = failed || !b;
				done = true;
			});

		uint32_t last = 0;
		bool order = true;
		bool seen = true;
		std::shared_ptr<gpu::texture> source;
		std::unique_ptr<gpu::texture> view;
		for(bool end = false; !end;)
		{
			end = done;
			{
				std::lock_guard<std::mutex> guard(lock);
				if(shown != source)
				{
					source = shown;
					view.reset();
				}
			}

			if(!source) continue;

			if(!view) view = p.dev->view_of(source);
			if(!view)
			{
				seen = false;
				break;
			}

			const uint32_t now = p.shows(view.get()) & 0xffffff;
			order = order && now >= last && now <= k_pictures;
			last = now;
			p.dev->next_frame();
		}

		painter.join();
		check(!failed, "pictures drawn on another thread");
		check(seen, "view_of");
		check(order, "the program sees whole pictures, in order");
		check(last == k_pictures, "and the last one");
		check(draw::device::get().generation() == generation, "no device lost");
	}

	// Direct3D 11's video frames on the program's device
	void video(program&)
	{
		draw::context& c = draw::device::get().thread_context();
		uint64_t generation = 0;
		auto d3d = frame_device(&generation);
		check(d3d && generation == draw::device::get().generation(), "frame_device");
		if(!d3d) return;

		D3D11_TEXTURE2D_DESC t{};
		t.Width = t.Height = 64;
		t.MipLevels = t.ArraySize = 1;
		t.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
		t.SampleDesc.Count = 1;
		t.BindFlags = D3D11_BIND_SHADER_RESOURCE;

		const std::vector<uint32_t> px(64 * 64, 0xff204060u);
		const D3D11_SUBRESOURCE_DATA init{px.data(), 64 * 4, 0};

		Microsoft::WRL::ComPtr<ID3D11Texture2D> frame;
		d3d->CreateTexture2D(&t, &init, &frame);

		draw::bitmap_options o;
		o.mode = draw::alpha::ignore;
		draw::bitmap_ptr b = new_target(c);
		draw::bitmap_ptr from = c.create_bitmap(frame.Get(), o);

		draw::bitmap_options read;
		read.cpu_read = true;
		read.cannot_draw = true;

		draw::bitmap_ptr pixels = c.create_bitmap(64, 64, read);
		check(b && from && pixels, "a bitmap of a Direct3D 11 texture");
		if(!b || !from || !pixels) return;

		c.set_target(b.get());
		c.begin_draw();
		c.draw_bitmap(*from, {0, 0, 64, 64}, 1, draw::interpolation::nearest);
		c.end_draw();
		c.set_target(nullptr);
		pixels->copy_from(nullptr, *b, nullptr);

		uint32_t pitch = 0;
		const uint8_t* m = pixels->map(pitch);
		check(m && *reinterpret_cast<const uint32_t*>(m + pitch * 30 + 30 * 4) == 0xff204060u, "its pixels");

		pixels->unmap();
	}

	void run(gpu::api a, draw::bitmap_ptr& before)
	{
		g_name = gpu::api_name(a);
		program p;
		if(!p.make(a)) return check(false, "the program's device");

		const uint64_t generation = draw::device::get().generation();
		check(draw::device::use_device(p.dev.get()), "use_device");
		check(draw::device::hosted() && draw::device::get().generation() != generation, "a new generation");
		check(draw::device::get().adapter_luid() == p.dev->adapter_luid() && draw::device::get().max_bitmap_size() >= 8192, "its GPU");

		uint64_t local = 0;
		uint64_t shared = 0;
		draw::device::get().gpu_memory(local, shared);
		check(local + shared > 0, "gpu_memory");

		two_threads(p);

		// something of the generation before is refused, not drawn with
		draw::context& c = draw::device::get().thread_context();
		draw::bitmap_ptr now = new_target(c);
		check(now && (!before || !now->copy_from(nullptr, *before, nullptr)), "bitmaps of an earlier device stay apart");
		before = now;

		video(p);

		for(const std::string& m : p.dev->debug_messages())
			if(m.find("error") != std::string::npos) check(false, m.c_str());

		// the program's device goes first, what was drawn after
		p.vertices.reset();
		p.target.reset();
		p.shader.reset();
		p.dev.reset();
		check(fill(c, *now, 0x123456), "drawing outlives the program's device");
	}
} // namespace

void test_host()
{
	draw::bitmap_ptr before;
	run(gpu::api::d3d12, before);
	run(gpu::api::vulkan, before);
	run(gpu::api::d3d12, before);

	g_name = "no program";
	check(!draw::device::use_device(nullptr) && !draw::device::hosted(), "back on its own device");
	check(draw::device::get().create_shared_picture(8, 8) == nullptr, "no shared pictures there");

	draw::context& c = draw::device::get().thread_context();
	draw::bitmap_ptr b = new_target(c);
	check(b && fill(c, *b, 0xffffff), "drawing");
}
