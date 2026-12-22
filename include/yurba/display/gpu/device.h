#pragma once

#include <yurba/display/gpu.h>

#include <windows.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace yurba
{
	namespace display
	{
		namespace d3d11
		{
			class device;
		}

		// One way to draw on Direct3D 11, Direct3D 12 and Vulkan: resources, pipelines with their state baked in, and
		// commands recorded in order. Picture rows go as the API has them: a program that keeps OpenGL's order flips
		// its clip y and presents with flip_rows.
		namespace gpu
		{
			enum class api : uint8_t
			{
				d3d11,
				d3d12,
				vulkan
			};

			const char* api_name(api a);

			enum class format : uint8_t
			{
				unknown,
				r8_unorm,
				rg8_unorm,
				rgba8_unorm,
				bgra8_unorm,
				r16_unorm,
				r32_float,
				rg32_float,
				rgb32_float, // vertices only
				rgba16_float,
				rgba32_float,
				d32_float
			};

			uint32_t format_bytes(format f);

			enum buffer_usage : uint32_t
			{
				buffer_vertex = 1,
				buffer_index = 2,
			};

			struct buffer_desc
			{
					uint64_t size = 0;
					uint32_t usage = buffer_vertex;
			};

			class buffer
			{
				public:
					virtual ~buffer() = default;

					const buffer_desc& desc() const { return m_desc; }

				protected:
					buffer_desc m_desc;
			};

			enum class texture_kind : uint8_t
			{
				tex2d,
				tex2d_array,
				tex3d
			};

			enum texture_usage : uint32_t
			{
				texture_sampled = 1,
				texture_render_target = 2,
				texture_depth = 4,
				// D3D11 only: shared with Direct3D 11 code of another library through native()
				texture_shared = 8,
			};

			struct texture_desc
			{
					texture_kind kind = texture_kind::tex2d;
					format fmt = format::rgba8_unorm;
					uint32_t width = 0;
					uint32_t height = 0;
					uint32_t depth = 1; // layers of an array, slices of a 3D texture
					uint32_t levels = 1;
					uint32_t samples = 1;
					uint32_t usage = texture_sampled;
			};

			class texture
			{
				public:
					virtual ~texture() = default;

					const texture_desc& desc() const { return m_desc; }

					// ID3D11Resource*, ID3D12Resource* or VkImage
					virtual void* native() const = 0;

				protected:
					texture_desc m_desc;
			};

			// Pixels copied out of a texture, kept for the CPU. Its desc's usage is not used.
			class readback
			{
				public:
					virtual ~readback() = default;

					const texture_desc& desc() const { return m_desc; }

					// Waits for the copies into it; rows are pitch bytes apart. Null when the device is lost.
					virtual const uint8_t* map(uint32_t& pitch) = 0;
					virtual void unmap() = 0;

				protected:
					texture_desc m_desc;
			};

			// A Direct3D 11 fence opened on another API.
			class fence
			{
				public:
					virtual ~fence() = default;

					// what it has reached
					virtual uint64_t value() const = 0;
			};

			// A texture as a draw target: one level of one layer.
			struct target_view
			{
					texture* tex = nullptr;
					uint32_t layer = 0;
					uint32_t level = 0;

					bool operator==(const target_view&) const = default;
			};

			enum class filter : uint8_t
			{
				nearest,
				linear
			};

			enum class address : uint8_t
			{
				clamp,
				wrap
			};

			struct sampler_desc
			{
					filter min = filter::linear;
					filter mag = filter::linear;
					filter mip = filter::nearest;
					bool mipmapped = false; // false: level 0 only
					address u = address::clamp;
					address v = address::clamp;
					address w = address::clamp;
					uint8_t anisotropy = 1; // above 1: anisotropic, if min, mag and mip are linear

					bool operator==(const sampler_desc&) const = default;
			};

			// Made by the device, kept as long as the device lives.
			class sampler
			{
				public:
					virtual ~sampler() = default;

					const sampler_desc& desc() const { return m_desc; }

				protected:
					sampler_desc m_desc;
			};

			// The fixed binding model all three APIs get: constant buffers in slots b0..b13, textures on units t0..t31
			// seen by both stages, and each stage's samplers (s0..s15) each taking the sampler of a unit.
			constexpr uint32_t k_constant_slots = 14;
			constexpr uint32_t k_texture_units = 32;
			constexpr uint32_t k_sampler_slots = 16;
			constexpr uint32_t k_max_targets = 8;
			constexpr uint32_t k_vertex_streams = 8;

			enum class texture_shape : uint8_t
			{
				tex2d,
				tex2d_array,
				tex3d,
				tex2d_ms,
				cube
			};

			// What one stage reads.
			struct stage_bindings
			{
					std::vector<uint8_t> constants;
					std::vector<uint32_t> constant_sizes; // (same order as constants)
					std::vector<uint8_t> textures;
					std::vector<texture_shape> texture_shapes; // (same order as textures)
					std::vector<uint8_t> sampler_units;        // [sampler slot] = texture unit
			};

			// A vertex shader input: the location vertex attributes name it by, its HLSL semantic (Direct3D) and its SPIR-V
			// location (Vulkan).
			struct shader_input
			{
					uint32_t location = 0;
					std::string semantic;
					uint32_t semantic_index = 0;
					uint32_t spirv_location = 0;
			};

			struct shader_desc
			{
					// DXBC for Direct3D, SPIR-V for Vulkan
					std::vector<uint8_t> vs;
					std::vector<uint8_t> ps;
					std::vector<shader_input> inputs;
					stage_bindings vertex;
					stage_bindings fragment;
					std::string name; // for messages
			};

			// Vulkan's set 0: constant slot N at binding N, texture unit N at k_spirv_textures + N and the sampler of unit N at
			// k_spirv_samplers + N.
			constexpr uint32_t k_spirv_textures = 16;
			constexpr uint32_t k_spirv_samplers = 48;

			// What SPIR-V code with those bindings reads (sampler_units: the units whose samplers it reads), and the locations
			// of its vertex inputs.
			bool reflect_spirv(const std::vector<uint8_t>& code, stage_bindings& out, std::vector<uint32_t>* inputs, std::string& error);

			class shader
			{
				public:
					virtual ~shader() = default;

					const shader_desc& desc() const { return m_desc; }

				protected:
					shader_desc m_desc;
			};

			enum class topology : uint8_t
			{
				triangle_list,
				triangle_strip
			};

			struct vertex_attribute
			{
					uint32_t location = 0;
					format fmt = format::r32_float;
					uint32_t offset = 0;

					bool operator==(const vertex_attribute&) const = default;
			};

			struct vertex_stream
			{
					uint32_t stride = 0;
					bool per_instance = false;
					std::vector<vertex_attribute> attributes;

					bool operator==(const vertex_stream&) const = default;
			};

			enum class compare : uint8_t
			{
				never,
				less,
				greater,
				always
			};

			enum class blend_factor : uint8_t
			{
				zero,
				one,
				src_alpha,
				inv_src_alpha,
				// the fragment shader's second output (dual-source blending)
				inv_src1_color,
				inv_src1_alpha
			};

			// how the weighted source and destination combine; min and max take them without the factors
			enum class blend_op : uint8_t
			{
				add,
				min,
				max
			};

			struct blend_state
			{
					bool enabled = false;
					blend_factor src = blend_factor::one;
					blend_factor dst = blend_factor::zero;
					blend_factor src_alpha = blend_factor::one;
					blend_factor dst_alpha = blend_factor::zero;
					blend_op op = blend_op::add;
					bool alpha_to_coverage = false;

					bool operator==(const blend_state&) const = default;
			};

			struct pipeline_desc
			{
					const shader* program = nullptr;
					// inputs of the shader no stream has read (0, 0, 0, 1)
					std::vector<vertex_stream> streams;
					topology prim = topology::triangle_list;

					bool cull_back = false; // fronts are clockwise
					bool wireframe = false;
					bool depth_clip = true;
					bool scissor = false;

					bool depth_test = false;
					bool depth_write = false;
					compare depth_compare = compare::less;

					blend_state blend;

					std::array<format, k_max_targets> targets{};
					uint32_t target_count = 0;
					format depth_format = format::unknown;
					uint32_t samples = 1;
			};

			class pipeline
			{
				public:
					virtual ~pipeline() = default;

					const pipeline_desc& desc() const { return m_desc; }

				protected:
					pipeline_desc m_desc;
			};

			struct viewport
			{
					float x = 0;
					float y = 0;
					float width = 0;
					float height = 0;
					float min_depth = 0;
					float max_depth = 1;
			};

			struct targets
			{
					std::array<target_view, k_max_targets> color{};
					uint32_t count = 0;
					target_view depth;
			};

			struct box
			{
					uint32_t x = 0;
					uint32_t y = 0;
					uint32_t z = 0;
					uint32_t width = 0;
					uint32_t height = 0;
					uint32_t depth = 1;
			};

			// Recorded in order and run by the GPU in that order. Bindings stay until changed. A texture on a unit that
			// is also a target of the draw reads nothing, except a depth the pipeline doesn't write, which is read while
			// it is tested.
			class commands
			{
				public:
					virtual ~commands() = default;

					virtual void set_targets(const targets& t) = 0;
					virtual void set_viewport(const viewport& v) = 0;
					// used by pipelines with scissor on
					virtual void set_scissor(const RECT& r) = 0;
					virtual void set_pipeline(const pipeline* p) = 0;
					virtual void set_vertex_buffer(uint32_t stream, const buffer* b, uint64_t offset = 0) = 0;
					// 32-bit indices
					virtual void set_index_buffer(const buffer* b) = 0;
					// copied now: a later change of data doesn't reach the draws recorded before it
					virtual void set_constants(uint32_t slot, const void* data, size_t size) = 0;
					virtual void set_texture(uint32_t unit, const texture* t, const sampler* s) = 0;

					virtual void draw(uint32_t vertex_count, uint32_t instance_count = 1, uint32_t first_vertex = 0,
					                  uint32_t first_instance = 0) = 0;
					virtual void draw_indexed(uint32_t index_count, uint32_t instance_count = 1, uint32_t first_index = 0,
					                          uint32_t first_instance = 0) = 0;

					// The targets set; only inside rect when there is one.
					virtual void clear(const float color[4], float depth, const RECT* rect = nullptr) = 0;

					virtual void write_buffer(buffer& b, uint64_t offset, const void* data, size_t size) = 0;
					// rows of row_bytes, slices of rows * row_bytes
					virtual void write_texture(texture& t, uint32_t layer, uint32_t level, const box& region, const void* data,
					                           uint32_t row_bytes) = 0;
					// region of level 0 of src to (x, y) of dst, of the same format; not onto itself
					virtual void copy_texture(texture& dst, uint32_t x, uint32_t y, texture& src, const box& region) = 0;
					virtual void copy_texture(readback& dst, uint32_t x, uint32_t y, texture& src, const box& region) = 0;
					// the levels from level 0 (device_caps::generate_mips)
					virtual void generate_mips(texture& t) = 0;
					// a multisampled colour or depth into a single-sampled one of the same size and format (depth: sample 0)
					virtual void resolve(texture& dst, texture& src) = 0;
					// Waits for the GPU and copies a region of one level of one layer into out, rows tightly packed.
					virtual bool read_texture(texture& t, uint32_t layer, const box& region, void* out) = 0;

					// GPU time of a section, read a few frames later (device::timer_ms); sections don't nest.
					virtual void timer_begin(int id) = 0;
					virtual void timer_end(int id) = 0;

					// Direct3D 11: other code used the immediate context, so everything is set again on the next draw
					virtual void state_changed() {}
			};

			struct swap_chain_options
			{
					bool vsync_off_tears = true; // present(false) isn't held to the monitor's refresh rate
					uint32_t buffers = 2;
			};

			class swap_chain
			{
				public:
					virtual ~swap_chain() = default;
					virtual bool resize(uint32_t width, uint32_t height) = 0;
					// Copies frame (the swap chain's size) into the back buffer, its rows turned over with flip_rows.
					virtual void copy_from(texture& frame, bool flip_rows) = 0;
					// after device::submit
					virtual present_result present(bool vsync) = 0;
					virtual uint32_t width() const = 0;
					virtual uint32_t height() const = 0;
			};

			struct device_caps
			{
					bool generate_mips = false;   // commands::generate_mips; else the program writes the levels
					bool shared_textures = false; // texture_shared
					bool open_textures = false;   // device::open_texture, open_fence
			};

			struct device_options
			{
					gpu_preference choice = gpu_preference::display;
					uint64_t adapter_luid = 0;  // 0: by choice
					bool force_warp = false;    // Direct3D: WARP; Vulkan: a CPU device if there is one
					uint32_t frame_latency = 2; // frames the CPU may queue ahead, up to 8
					// Direct3D 12: draws with other textures than the one before that fit a frame; more wait for the GPU
					uint32_t frame_draws = 12500;
					// Direct3D 12 and Vulkan: what a frame's uploads take at a time, and Vulkan's textures and buffers
					uint32_t upload_block = 16u << 20;
					uint32_t memory_block = 64u << 20;
			};

			class device
			{
				public:
					// null if the API can't start on this computer
					static std::unique_ptr<device> create(api a, const device_options& options = {});
					// Direct3D 11 on a device made elsewhere; its owner's lock is held around every use of the commands
					static std::unique_ptr<device> adopt(std::shared_ptr<d3d11::device> d);

					virtual ~device() = default;

					virtual api kind() const = 0;
					virtual const device_caps& caps() const = 0;
					virtual uint64_t adapter_luid() const = 0;
					virtual std::string adapter_name() const = 0;
					virtual bool warp() const = 0;
					// native device: ID3D11Device*, ID3D12Device*, VkDevice
					virtual void* native() const = 0;
					// the most samples up to wanted a target of f takes (1: none)
					virtual uint32_t max_samples(format f, uint32_t wanted) const = 0;

					virtual std::unique_ptr<buffer> create_buffer(const buffer_desc& desc, const void* data = nullptr) = 0;
					// With pixels, level 0 of a 2D texture starts with them; row_bytes between rows.
					virtual std::unique_ptr<texture> create_texture(const texture_desc& desc, const void* pixels = nullptr,
					                                                uint32_t row_bytes = 0) = 0;

					// a texture made elsewhere on this device (Direct3D 11: an ID3D11Texture2D*), described by desc; null on other APIs
					virtual std::unique_ptr<texture> wrap_texture(void* native, const texture_desc& desc) { return nullptr; }

					// 2D, one level, for the CPU to read
					virtual std::unique_ptr<readback> create_readback(format fmt, uint32_t width, uint32_t height) = 0;

					// Direct3D 12 and Vulkan: a texture and a fence Direct3D 11 made on the same GPU, by their NT handles, which stay
					// the caller's. The texture is Direct3D 11's until acquire and again after release.
					virtual std::unique_ptr<texture> open_texture(HANDLE shared, const texture_desc& desc) { return nullptr; }

					virtual std::unique_ptr<fence> open_fence(HANDLE shared) { return nullptr; }

					// what is submitted from now on waits until f reaches value, and may use t
					virtual void acquire(texture& t, fence& f, uint64_t value) {}

					// f reaches value when the GPU is done with what was recorded, and t is Direct3D 11's again. That is submitted
					// now, or with the rest of the frame.
					virtual void release(texture& t, fence& f, uint64_t value, bool now = true) {}

					// Direct3D 12 and Vulkan: a second device on this one's GPU device and queue, for one other thread at a time.
					// Commands, memory and pipelines are its own, and it may outlive this one. What one of the two made is used
					// with it only; pictures pass between them by publish and view_of.
					virtual std::unique_ptr<device> share(const device_options& options = {}) { return nullptr; }

					// Sends what was recorded; from then on the sharing devices see t's new picture. All that wrote t since the
					// last publish must be in that one submission.
					virtual void publish(texture& t) {}

					// A texture a sharing device published, to sample here. It is kept until the GPU is done with it, and may be
					// let go on this device's thread.
					virtual std::unique_ptr<texture> view_of(std::shared_ptr<texture> t) { return nullptr; }

					virtual const sampler* get_sampler(const sampler_desc& desc) = 0;
					// null and error: the API refused the code
					virtual std::unique_ptr<shader> create_shader(const shader_desc& desc, std::string& error) = 0;
					// made on first use and kept with the device; null: the API refused it (told once)
					virtual const pipeline* get_pipeline(const pipeline_desc& desc) = 0;
					// a shader going away: its pipelines go with it
					virtual void forget_shader(const shader* s) = 0;

					virtual std::unique_ptr<swap_chain> create_swap_chain(HWND window, uint32_t width, uint32_t height,
					                                                      const swap_chain_options& options = {}) = 0;

					virtual commands& cmd() = 0;
					// what was recorded to the GPU
					virtual void submit() = 0;
					// after the frame was presented: waits until the GPU is done with the frame before the last
					virtual void next_frame() = 0;
					// waits until the GPU is idle
					virtual void wait_idle() = 0;
					virtual bool lost() const = 0;

					virtual void timers_new_frame(bool enabled) = 0;
					virtual float timer_ms(int id) const = 0;

					// the API's warnings and errors since the last call, each text once (YURBA_D3D_DEBUG=1, Vulkan's validation layer)
					virtual std::vector<std::string> debug_messages() { return {}; }
			};
		} // namespace gpu
	} // namespace display
} // namespace yurba
