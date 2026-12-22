#pragma once
// One command list a frame, two frames in flight. Writes into buffers and textures are copies from an upload ring
// recorded in order with the draws. Each resource knows the state the list leaves it in and is moved with a barrier when
// a use needs another. One root signature: b0..b13 as root constant buffers, t0..t31 as a table copied into a
// shader-visible ring when the textures change, and each stage's 16 samplers as a table kept by what it holds.

#include "../common.h"

#include <yurba/display/d3d12.h>

#include <wrl/client.h>

#include <map>
#include <unordered_map>

namespace yurba
{
	namespace display
	{
		namespace gpu
		{
			namespace d12
			{
				using Microsoft::WRL::ComPtr;

				class device_impl;

				// A resource and the state the command list leaves it in.
				struct resource
				{
						ComPtr<ID3D12Resource> res;
						D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COMMON;

						ID3D12Resource* get() const { return res.Get(); }
				};

				// CPU-only descriptors of one type.
				class descriptor_pool
				{
					public:
						void init(ID3D12Device* dev, D3D12_DESCRIPTOR_HEAP_TYPE type);
						D3D12_CPU_DESCRIPTOR_HANDLE allocate();
						void free(D3D12_CPU_DESCRIPTOR_HANDLE handle);

					private:
						ID3D12Device* m_dev = nullptr;
						D3D12_DESCRIPTOR_HEAP_TYPE m_type{};
						UINT m_step = 0;
						std::vector<ComPtr<ID3D12DescriptorHeap>> m_heaps;
						std::vector<D3D12_CPU_DESCRIPTOR_HANDLE> m_free;
				};

				// A place in the upload ring: valid until the GPU is done with the frame it was taken in.
				struct upload
				{
						uint8_t* cpu = nullptr;
						D3D12_GPU_VIRTUAL_ADDRESS gpu = 0;
						ID3D12Resource* buffer = nullptr;
						uint64_t offset = 0;
				};

				class buffer_impl : public buffer
				{
					public:
						buffer_impl(device_impl& owner, const buffer_desc& d) : m_owner(owner) { m_desc = d; }

						~buffer_impl() override;

						resource r;

					private:
						device_impl& m_owner;
				};

				class texture_impl : public texture
				{
					public:
						texture_impl(device_impl& owner, const texture_desc& d) : m_owner(owner) { m_desc = d; }

						~texture_impl() override;

						void* native() const override { return r.get(); }

						bool depth() const { return (m_desc.usage & texture_depth) != 0; }

						D3D12_CPU_DESCRIPTOR_HANDLE srv{};
						D3D12_CPU_DESCRIPTOR_HANDLE rtv(uint32_t layer, uint32_t level);
						D3D12_CPU_DESCRIPTOR_HANDLE dsv(bool read_only);

						mutable resource r;

					private:
						device_impl& m_owner;
						std::map<uint32_t, D3D12_CPU_DESCRIPTOR_HANDLE> m_rtv;
						D3D12_CPU_DESCRIPTOR_HANDLE m_dsv[2]{};
				};

				class readback_impl : public readback
				{
					public:
						readback_impl(device_impl& owner, const texture_desc& d, uint32_t pitch) : m_owner(owner), pitch(pitch)
						{
							m_desc = d;
						}

						~readback_impl() override;

						const uint8_t* map(uint32_t& row_pitch) override;
						void unmap() override;

						ComPtr<ID3D12Resource> buffer;
						// the frame that copied into it last
						uint64_t serial = 0;

					private:
						device_impl& m_owner;

					public:
						const uint32_t pitch;
				};

				class fence_impl : public fence
				{
					public:
						ComPtr<ID3D12Fence> handle;

						uint64_t value() const override { return handle->GetCompletedValue(); }
				};

				class sampler_impl : public sampler
				{
					public:
						explicit sampler_impl(const sampler_desc& d) { m_desc = d; }
				};

				class shader_impl : public shader
				{
					public:
						explicit shader_impl(const shader_desc& d);

						// the shape each unit is read as (2D for the rest)
						std::array<texture_shape, k_texture_units> shapes{};
				};

				class pipeline_impl : public pipeline
				{
					public:
						explicit pipeline_impl(const pipeline_desc& d) { m_desc = d; }

						ComPtr<ID3D12PipelineState> pso;
						D3D12_PRIMITIVE_TOPOLOGY topology = D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
						bool needs_zero = false;
						bool depth_writes = false;
				};

				class commands_impl : public commands
				{
					public:
						// the most a constant buffer holds (4096 16-byte rows)
						static constexpr size_t k_max_constants = 65536;

						explicit commands_impl(device_impl& owner) : m_owner(owner) {}

						void set_targets(const targets& t) override;
						void set_viewport(const viewport& v) override;
						void set_scissor(const RECT& r) override;
						void set_pipeline(const pipeline* p) override;
						void set_vertex_buffer(uint32_t stream, const buffer* b, uint64_t offset) override;
						void set_index_buffer(const buffer* b) override;
						void set_constants(uint32_t slot, const void* data, size_t size) override;
						void set_texture(uint32_t unit, const texture* t, const sampler* s) override;
						void draw(uint32_t vertex_count, uint32_t instance_count, uint32_t first_vertex, uint32_t first_instance) override;
						void draw_indexed(uint32_t index_count, uint32_t instance_count, uint32_t first_index,
						                  uint32_t first_instance) override;
						void clear(const float color[4], float depth, const RECT* rect) override;
						void write_buffer(buffer& b, uint64_t offset, const void* data, size_t size) override;
						void write_texture(texture& t, uint32_t layer, uint32_t level, const box& region, const void* data,
						                   uint32_t row_bytes) override;

						void copy_texture(texture& dst, uint32_t x, uint32_t y, texture& src, const box& region) override;
						void copy_texture(readback& dst, uint32_t x, uint32_t y, texture& src, const box& region) override;

						void generate_mips(texture&) override {}

						void resolve(texture& dst, texture& src) override;
						bool read_texture(texture& t, uint32_t layer, const box& region, void* out) override;
						void timer_begin(int id) override;
						void timer_end(int id) override;

						// the list was started again: everything is set again on the next draw
						void invalidate();
						void forget(const texture_impl* t);
						void forget(const buffer_impl* b);
						// a shader going away: its pipelines go too
						void forget(const shader* s);

					private:
						device_impl& m_owner;

						targets m_targets;
						viewport m_viewport;
						RECT m_scissor{};
						const pipeline_impl* m_pipeline = nullptr;

						struct stream
						{
								buffer_impl* buffer = nullptr;
								uint64_t offset = 0;
						};

						stream m_streams[k_vertex_streams];
						buffer_impl* m_index = nullptr;

						// a slot's bytes, and where the ring has them for the frame in serial
						struct constants
						{
								std::vector<uint8_t> bytes;
								D3D12_GPU_VIRTUAL_ADDRESS gpu = 0;
								size_t size = 0;
								uint64_t serial = 0;
						};

						constants m_constants[k_constant_slots];

						struct unit
						{
								texture_impl* tex = nullptr;
								const sampler_impl* smp = nullptr;
						};

						unit m_units[k_texture_units];

						// what the list has
						ID3D12PipelineState* m_last_pso = nullptr;
						bool m_targets_dirty = true;
						bool m_last_read_only = false;
						bool m_viewport_dirty = true;
						D3D12_RECT m_last_scissor{-1, -1, -1, -1};
						D3D12_PRIMITIVE_TOPOLOGY m_last_topology = D3D_PRIMITIVE_TOPOLOGY_UNDEFINED;
						D3D12_CPU_DESCRIPTOR_HANDLE m_last_views[k_texture_units]{};
						D3D12_GPU_DESCRIPTOR_HANDLE m_last_view_table{};
						bool m_views_valid = false;
						D3D12_GPU_VIRTUAL_ADDRESS m_zero_cb = 0;
						uint64_t m_zero_serial = 0;

						void apply_targets(bool read_only_depth);
						bool prepare();
						D3D12_GPU_VIRTUAL_ADDRESS constants_at(uint32_t slot, size_t wanted);
						D3D12_GPU_DESCRIPTOR_HANDLE view_table(const D3D12_CPU_DESCRIPTOR_HANDLE* views);
				};

				class swap_chain_impl : public swap_chain
				{
					public:
						swap_chain_impl(device_impl& owner, std::unique_ptr<d3d12::surface> s) : m_owner(owner), m_surface(std::move(s)) {}

						bool resize(uint32_t width, uint32_t height) override;
						void copy_from(texture& frame, bool flip_rows) override;
						present_result present(bool vsync) override;

						uint32_t width() const override { return static_cast<uint32_t>(m_surface->width()); }

						uint32_t height() const override { return static_cast<uint32_t>(m_surface->height()); }

					private:
						device_impl& m_owner;
						std::unique_ptr<d3d12::surface> m_surface;
				};

				class device_impl : public device
				{
					public:
						static constexpr int k_max_frames = 8;
						static constexpr int k_timers = 32;
						static constexpr uint32_t k_sampler_sets = 2048 / k_sampler_slots;

						device_impl(std::shared_ptr<d3d12::device> d, const device_options& o);
						~device_impl() override;

						bool valid() const { return m_list && m_root; }

						api kind() const override { return api::d3d12; }

						const device_caps& caps() const override { return m_caps; }

						uint64_t adapter_luid() const override { return m_device->adapter_luid(); }

						std::string adapter_name() const override;

						bool warp() const override { return m_device->warp(); }

						void* native() const override { return dev; }

						uint32_t max_samples(format f, uint32_t wanted) const override;

						std::unique_ptr<buffer> create_buffer(const buffer_desc& desc, const void* data) override;
						std::unique_ptr<texture> create_texture(const texture_desc& desc, const void* pixels, uint32_t row_bytes) override;
						std::unique_ptr<readback> create_readback(format fmt, uint32_t width, uint32_t height) override;
						std::unique_ptr<texture> open_texture(HANDLE shared, const texture_desc& desc) override;
						std::unique_ptr<fence> open_fence(HANDLE shared) override;
						void acquire(texture& t, fence& f, uint64_t value) override;
						void release(texture& t, fence& f, uint64_t value, bool now) override;
						std::unique_ptr<device> share(const device_options& o) override;
						void publish(texture& t) override;
						std::unique_ptr<texture> view_of(std::shared_ptr<texture> t) override;
						const sampler* get_sampler(const sampler_desc& desc) override;
						std::unique_ptr<shader> create_shader(const shader_desc& desc, std::string& error) override;
						const pipeline* get_pipeline(const pipeline_desc& desc) override;
						void forget_shader(const shader* s) override;
						std::unique_ptr<swap_chain> create_swap_chain(HWND window, uint32_t width, uint32_t height,
						                                              const swap_chain_options& options) override;

						commands& cmd() override { return *m_cmd; }

						void submit() override;
						void next_frame() override;
						void wait_idle() override;

						bool lost() const override { return m_lost || m_device->removed(); }

						void timers_new_frame(bool enabled) override;

						float timer_ms(int id) const override { return id >= 0 && id < k_timers ? m_timer_ms[id] : 0.0f; }

						std::vector<std::string> debug_messages() override;

						ID3D12Device* dev = nullptr;
						descriptor_pool srv_pool;
						descriptor_pool rtv_pool;
						descriptor_pool dsv_pool;

						ID3D12GraphicsCommandList* list() const { return m_list.Get(); }

						commands_impl& commands_of() { return *m_cmd; }

						uint64_t serial() const { return m_serial; }

						void set_lost() { m_lost = true; }

						const std::shared_ptr<d3d12::device>& display_device() const { return m_device; }

						void transition(resource& r, D3D12_RESOURCE_STATES state);
						// size bytes of the upload ring (align: a power of two)
						upload take(uint64_t size, uint64_t align = 256);

						// kept until the GPU is done with the frame that used it last
						void retire(ComPtr<IUnknown> r) { m_slots[m_slot].garbage.push_back(std::move(r)); }

						// the GPU done with what the frame in serial recorded, sent first if it wasn't; false: the device is lost
						bool wait_serial(uint64_t serial);

						// submits and waits for the GPU (readbacks; the rings start over)
						void flush();

						// shader-visible tables
						D3D12_GPU_DESCRIPTOR_HANDLE sampler_table(const sampler_desc* descs, int count);

						D3D12_CPU_DESCRIPTOR_HANDLE null_view(texture_shape s) const { return m_null[static_cast<int>(s)]; }

						D3D12_CPU_DESCRIPTOR_HANDLE view_heap_cpu(uint32_t at) const;
						D3D12_GPU_DESCRIPTOR_HANDLE view_heap_gpu(uint32_t at) const;
						// k_texture_units places in the view ring (false: the frame's part is full, flush first)
						bool take_views(uint32_t& at);

						bool view_room() const { return m_view_used + k_texture_units <= m_views_per_slot; }

						bool sampler_room() const { return m_sampler_sets.size() + 2 <= k_sampler_sets; }

						// room for a draw's views and samplers (both rings start over after a wait for the GPU); a flush loses what
						// is set on the list, so this comes before setting it
						void make_room()
						{
							if(!view_room()) flush();

							if(!sampler_room())
							{
								flush();
								m_sampler_sets.clear();
							}
						}

						D3D12_GPU_VIRTUAL_ADDRESS zero_vertex() const { return m_zero_vb.res ? m_zero_vb.res->GetGPUVirtualAddress() : 0; }

						// The backend's own full-screen passes: pso with t0 = srv, into the targets set on the list after make_room().
						void draw_fullscreen(ID3D12PipelineState* pso, D3D12_CPU_DESCRIPTOR_HANDLE srv);
						ComPtr<ID3D12PipelineState> internal_pipeline(const std::vector<uint8_t>& ps, DXGI_FORMAT rtv_format,
						                                              bool write_depth);

						ComPtr<ID3D12PipelineState> depth_resolve_pso;
						ComPtr<ID3D12PipelineState> copy_pso;
						ComPtr<ID3D12PipelineState> copy_flip_pso;

						ID3D12QueryHeap* timestamps() const { return m_timestamps.Get(); }

						bool timers_on = false;
						int timer_ring = 0;
						bool timer_used[k_timers][3] = {};
						bool timer_resolved[k_timers][3] = {};

						static UINT timer_query(int id, int ring, int end) { return static_cast<UINT>((id * 3 + ring) * 2 + end); }

					private:
						std::shared_ptr<d3d12::device> m_device;
						device_caps m_caps;
						std::unique_ptr<commands_impl> m_cmd;
						ComPtr<ID3D12RootSignature> m_root;
						ComPtr<ID3D12GraphicsCommandList> m_list;
						// signalled after the next submission
						std::vector<std::pair<ComPtr<ID3D12Fence>, uint64_t>> m_signals;
						bool m_recording = false;
						uint64_t m_serial = 1;
						bool m_lost = false;

						struct chunk
						{
								ComPtr<ID3D12Resource> buffer;
								uint8_t* cpu = nullptr;
								uint64_t size = 0;
						};

						struct slot
						{
								ComPtr<ID3D12CommandAllocator> allocator;
								uint64_t fence = 0;
								uint64_t serial = 0;
								std::vector<chunk> chunks;
								size_t chunk = 0;
								uint64_t used = 0;
								std::vector<ComPtr<IUnknown>> garbage;
						};

						slot m_slots[k_max_frames];
						int m_frames = 2;
						uint64_t m_upload_block = 0;
						uint32_t m_views_per_slot = 0;
						int m_slot = 0;
						void begin();
						void make_srv(texture_impl& t);

						ComPtr<ID3D12DescriptorHeap> m_view_heap;
						ComPtr<ID3D12DescriptorHeap> m_sampler_heap;
						UINT m_view_step = 0;
						UINT m_sampler_step = 0;
						uint32_t m_view_ring = 0;
						uint32_t m_view_used = 0;
						std::unordered_map<std::string, uint32_t> m_sampler_sets;
						D3D12_CPU_DESCRIPTOR_HANDLE m_null[5]{};

						std::unordered_map<uint32_t, std::unique_ptr<sampler_impl>> m_samplers;
						std::unordered_map<std::string, std::unique_ptr<pipeline_impl>> m_pipelines;
						std::vector<uint8_t> m_fullscreen_vs;
						resource m_zero_vb;

						ComPtr<ID3D12QueryHeap> m_timestamps;
						ComPtr<ID3D12Resource> m_timer_readback;
						UINT64 m_timer_frequency = 0;
						float m_timer_ms[k_timers] = {};

						ComPtr<ID3D12InfoQueue> m_info;
						std::vector<std::string> m_seen;
						std::vector<std::string> m_notes;
				};

				std::vector<uint8_t> compile_hlsl(const char* source, const char* target);
			} // namespace d12
		} // namespace gpu
	} // namespace display
} // namespace yurba
