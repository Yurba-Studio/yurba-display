#pragma once
// One command buffer a frame, two frames in flight; the copy into the window goes into a second buffer, submitted after the
// image is acquired. Writes into buffers and textures are copies from an upload ring recorded in order with the draws.
// Each image knows the layout the commands leave it in and is moved with a barrier when a use needs another. Draws go into
// dynamic rendering, begun when a draw needs it and ended by copies and barriers. Each shader has its own set layout (the
// bindings of device.h); a draw whose bindings changed writes a new set from the frame's pools.

#include "../common.h"

#include <yurba/display/vulkan.h>

#include <functional>
#include <map>
#include <unordered_map>

// clang-format off
#define YURBA_GPU_VK_FUNCTIONS(X)                                                                                                        \
	X(vkCreateBuffer) X(vkDestroyBuffer) X(vkGetBufferMemoryRequirements) X(vkBindBufferMemory) X(vkCreateImage) X(vkDestroyImage)   \
	X(vkGetImageMemoryRequirements) X(vkBindImageMemory) X(vkCreateImageView) X(vkDestroyImageView) X(vkCreateSampler)               \
	X(vkDestroySampler) X(vkAllocateMemory) X(vkFreeMemory) X(vkMapMemory) X(vkCreateShaderModule) X(vkDestroyShaderModule)          \
	X(vkCreateDescriptorSetLayout) X(vkDestroyDescriptorSetLayout) X(vkCreatePipelineLayout) X(vkDestroyPipelineLayout)              \
	X(vkCreateGraphicsPipelines) X(vkDestroyPipeline) X(vkCreateDescriptorPool) X(vkDestroyDescriptorPool)                          \
	X(vkResetDescriptorPool) X(vkAllocateDescriptorSets) X(vkUpdateDescriptorSets) X(vkCreateCommandPool) X(vkDestroyCommandPool)    \
	X(vkResetCommandPool) X(vkAllocateCommandBuffers) X(vkBeginCommandBuffer) X(vkEndCommandBuffer) X(vkQueueSubmit)                 \
	X(vkCreateFence) X(vkDestroyFence) X(vkWaitForFences) X(vkResetFences) X(vkCreateQueryPool) X(vkDestroyQueryPool)                \
	X(vkGetQueryPoolResults) X(vkResetQueryPool) X(vkCmdWriteTimestamp) X(vkCmdBeginRendering) X(vkCmdEndRendering)                  \
	X(vkCmdPipelineBarrier) X(vkCmdCopyBuffer) X(vkCmdCopyBufferToImage) X(vkCmdCopyImageToBuffer) X(vkCmdResolveImage)              \
	X(vkCmdBlitImage) X(vkCmdBindPipeline) X(vkCmdBindDescriptorSets) X(vkCmdBindVertexBuffers) X(vkCmdBindIndexBuffer)              \
	X(vkCmdDraw) X(vkCmdDrawIndexed) X(vkCmdSetViewport) X(vkCmdSetScissor) X(vkCmdClearAttachments) X(vkCmdClearColorImage)   \
	X(vkCmdCopyImage) X(vkCreateSemaphore) X(vkDestroySemaphore) X(vkGetSemaphoreCounterValue)
// clang-format on

namespace yurba
{
	namespace display
	{
		namespace gpu
		{
			namespace vk
			{
#define YURBA_GPU_VK_DECLARE(name) inline PFN_##name name = nullptr;
				YURBA_GPU_VK_FUNCTIONS(YURBA_GPU_VK_DECLARE)
#undef YURBA_GPU_VK_DECLARE

				// all of them from d; false (and the missing one's name) if any is missing
				bool load_functions(const vulkan::device& d, std::string& missing);

				VkFormat vk_format(format f);

				class device_impl;

				// A piece of a memory block, or memory of its own (pool -1).
				struct memory
				{
						VkDeviceMemory handle = VK_NULL_HANDLE;
						VkDeviceSize offset = 0;
						VkDeviceSize size = 0;
						uint8_t* mapped = nullptr;
						int pool = -1;
						int block = -1;

						explicit operator bool() const { return handle != VK_NULL_HANDLE; }
				};

				// Blocks by memory type, buffers and images apart, handed out first-fit.
				class allocator
				{
					public:
						void init(VkDevice dev, const VkPhysicalDeviceMemoryProperties& props, VkDeviceSize block_size)
						{
							m_dev = dev;
							m_block_size = block_size;
							m_props = props;
						}

						memory allocate(const VkMemoryRequirements& req, VkMemoryPropertyFlags wanted, bool image);
						void free(const memory& m);
						void release();
						// the memory type with these properties, -1 if there is none
						int type_for(uint32_t bits, VkMemoryPropertyFlags wanted) const;

					private:
						struct range
						{
								VkDeviceSize offset;
								VkDeviceSize size;
						};

						struct block
						{
								VkDeviceMemory handle = VK_NULL_HANDLE;
								uint8_t* mapped = nullptr;
								std::vector<range> free;
						};

						struct pool
						{
								uint32_t type = 0;
								bool image = false;
								std::vector<block> blocks;
						};

						VkDevice m_dev = VK_NULL_HANDLE;
						VkPhysicalDeviceMemoryProperties m_props{};
						VkDeviceSize m_block_size = 0;
						std::vector<pool> m_pools;

						bool allocate_raw(int type, VkDeviceSize size, VkDeviceMemory& out, uint8_t*& mapped);
				};

				// An image and the layout the commands leave it in.
				struct image
				{
						VkImage handle = VK_NULL_HANDLE;
						memory mem;
						VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
						VkImageAspectFlags aspect = VK_IMAGE_ASPECT_COLOR_BIT;
				};

				struct raw_buffer
				{
						VkBuffer handle = VK_NULL_HANDLE;
						memory mem;
				};

				// A place in the upload ring: valid until the GPU is done with the frame it was taken in.
				struct upload
				{
						uint8_t* cpu = nullptr;
						VkBuffer buffer = VK_NULL_HANDLE;
						VkDeviceSize offset = 0;
				};

				class buffer_impl : public buffer
				{
					public:
						buffer_impl(device_impl& owner, const buffer_desc& d) : m_owner(owner) { m_desc = d; }

						~buffer_impl() override;

						raw_buffer b;

						// what copies have written, in the stretch of them with this number
						uint64_t stretch = 0;
						VkDeviceSize written_from = 0;
						VkDeviceSize written_to = 0;

					private:
						device_impl& m_owner;
				};

				class texture_impl : public texture
				{
					public:
						texture_impl(device_impl& owner, const texture_desc& d) : m_owner(owner) { m_desc = d; }

						~texture_impl() override;

						void* native() const override { return img.handle; }

						bool depth() const { return (m_desc.usage & texture_depth) != 0; }

						// one level of one layer, to draw into
						VkImageView target(uint32_t layer, uint32_t level);

						image img;
						VkImageView view = VK_NULL_HANDLE; // sampled; null if not texture_sampled
						// another device's texture whose image this is
						std::shared_ptr<texture> source;

					private:
						device_impl& m_owner;
						std::map<uint32_t, VkImageView> m_targets;
				};

				class readback_impl : public readback
				{
					public:
						readback_impl(device_impl& owner, const texture_desc& d) : m_owner(owner) { m_desc = d; }

						~readback_impl() override;

						const uint8_t* map(uint32_t& pitch) override;

						void unmap() override {}

						raw_buffer b;
						// the frame that copied into it last
						uint64_t serial = 0;

					private:
						device_impl& m_owner;
				};

				class fence_impl : public fence
				{
					public:
						explicit fence_impl(device_impl& owner) : m_owner(owner) {}

						~fence_impl() override;

						uint64_t value() const override;

						VkSemaphore handle = VK_NULL_HANDLE;

					private:
						device_impl& m_owner;
				};

				class sampler_impl : public sampler
				{
					public:
						sampler_impl(const sampler_desc& d, VkSampler s) : handle(s) { m_desc = d; }

						VkSampler handle;
				};

				class shader_impl : public shader
				{
					public:
						shader_impl(device_impl& owner, const shader_desc& d) : m_owner(owner) { m_desc = d; }

						~shader_impl() override;

						VkShaderModule vs = VK_NULL_HANDLE;
						VkShaderModule ps = VK_NULL_HANDLE;
						VkDescriptorSetLayout set = VK_NULL_HANDLE;
						VkPipelineLayout layout = VK_NULL_HANDLE;
						std::vector<VkDescriptorSetLayoutBinding> bindings;
						uint32_t block_sizes[k_constant_slots] = {};
						std::array<texture_shape, k_texture_units> shapes{};
						// SPIR-V location -> the attribute location that feeds it
						std::vector<std::pair<uint32_t, uint32_t>> inputs;

					private:
						device_impl& m_owner;
				};

				class pipeline_impl : public pipeline
				{
					public:
						pipeline_impl(device_impl& owner, const pipeline_desc& d) : m_owner(owner) { m_desc = d; }

						~pipeline_impl() override;

						VkPipeline handle = VK_NULL_HANDLE;
						bool needs_zero = false;
						bool depth_writes = false;

					private:
						device_impl& m_owner;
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

						// a new command buffer: everything is set again on the next draw
						void invalidate();
						void forget(const texture_impl* t);
						void forget(const buffer_impl* b);
						// a shader going away: its pipelines go too
						void forget(const shader* s);

						void end_rendering();
						// before copies: rendering ends, and the writes so far are done before the copies touch anything
						void begin_transfer();
						// a barrier moving i to layout (outside rendering)
						void transition(image& i, VkImageLayout layout);
						// the image taken from Direct3D 11 in the general layout, or given back in it
						void hand_over(image& i, bool take);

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
								upload at;
								size_t size = 0;
								uint64_t serial = 0;
						};

						constants m_constants[k_constant_slots];
						upload m_zero;
						uint64_t m_zero_serial = 0;

						struct unit
						{
								texture_impl* tex = nullptr;
								const sampler_impl* smp = nullptr;
						};

						unit m_units[k_texture_units];

						// rendering: begun with the targets' views, ended by copies, barriers and target changes
						bool m_rendering = false;
						bool m_rendering_read_only = false;
						// copies were recorded and nothing waits for them yet; goes on into the next command buffer
						bool m_transfer = false;
						// counts the stretches of copies with no barrier for what they write
						uint64_t m_stretch = 0;
						std::array<VkImageView, k_max_targets + 1> m_rendering_views{};

						// what the command buffer has
						VkPipeline m_last_pipeline = VK_NULL_HANDLE;
						bool m_viewport_dirty = true;
						VkRect2D m_last_scissor{{-1, -1}, {0, 0}};
						std::vector<uint64_t> m_last_writes;
						VkDescriptorSet m_last_set = VK_NULL_HANDLE;

						void full_barrier();
						bool target_size(uint32_t& width, uint32_t& height) const;
						void ensure_rendering(bool read_only_depth);
						bool prepare();
						upload constants_at(uint32_t slot, size_t size);
				};

				class swap_chain_impl : public swap_chain
				{
					public:
						swap_chain_impl(device_impl& owner, std::unique_ptr<vulkan::surface> s, uint32_t width, uint32_t height)
							: m_owner(owner), m_surface(std::move(s)), m_width(width), m_height(height)
						{
						}

						~swap_chain_impl() override;

						bool resize(uint32_t width, uint32_t height) override;
						void copy_from(texture& frame, bool flip_rows) override;
						present_result present(bool vsync) override;

						// (the surface is made again at the next acquire)
						uint32_t width() const override { return m_width; }

						uint32_t height() const override { return m_height; }

					private:
						device_impl& m_owner;
						std::unique_ptr<vulkan::surface> m_surface;
						uint32_t m_width;
						uint32_t m_height;
						bool m_acquired = false;
				};

				class device_impl : public device
				{
					public:
						static constexpr int k_max_frames = 8;
						static constexpr int k_timers = 32;

						// shared: another device_impl of d loaded the functions
						device_impl(std::shared_ptr<vulkan::device> d, const device_options& o, bool shared = false);
						~device_impl() override;

						bool valid() const { return m_valid; }

						api kind() const override { return api::vulkan; }

						const device_caps& caps() const override { return m_caps; }

						uint64_t adapter_luid() const override { return m_device->adapter_luid(); }

						std::string adapter_name() const override { return m_device->properties().deviceName; }

						bool warp() const override { return false; }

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

						bool lost() const override { return m_device->lost(); }

						void timers_new_frame(bool enabled) override;

						float timer_ms(int id) const override { return id >= 0 && id < k_timers ? m_timer_ms[id] : 0.0f; }

						std::vector<std::string> debug_messages() override;

						VkDevice dev = VK_NULL_HANDLE;
						allocator memory_pool;

						const std::shared_ptr<vulkan::device>& display_device() const { return m_device; }

						VkCommandBuffer cmd_buffer() const { return m_buffer; }

						commands_impl& commands_of() { return *m_cmd; }

						uint64_t serial() const { return m_serial; }

						VkDeviceSize constant_align() const { return m_constant_align; }

						bool make_buffer(VkDeviceSize size, VkBufferUsageFlags usage, VkMemoryPropertyFlags flags, raw_buffer& out);
						bool make_image(const VkImageCreateInfo& info, image& out);
						VkImageView make_view(const image& i, VkFormat f, VkImageViewType type, uint32_t first_level, uint32_t levels,
						                      uint32_t first_layer, uint32_t layers);

						// kept until the GPU is done with the frame that used it last
						void retire(std::function<void()> destroy) { m_slots[m_slot].garbage.push_back(std::move(destroy)); }

						void retire(raw_buffer& b);
						void retire(image& i);
						void retire(VkImageView v);

						// size bytes of the upload ring (align: a power of two)
						upload take(VkDeviceSize size, VkDeviceSize align = 256);
						VkDescriptorSet allocate_set(VkDescriptorSetLayout layout);

						// the GPU done with what the frame in serial recorded, sent first if it wasn't; false: the device is lost
						bool wait_serial(uint64_t serial);

						// submits and waits for the GPU (readbacks; the rings start over)
						void flush();
						// sends what is recorded so far and goes on in the frame's second buffer (the copy into the window)
						void split();

						// the semaphores the frame's last submit waits for and signals
						void set_present(VkSemaphore acquired, VkSemaphore ready)
						{
							m_wait = acquired;
							m_signal = ready;
						}

						VkImageView null_view(texture_shape s) const { return m_null[static_cast<int>(s)].view; }

						VkBuffer zero_vertex() const { return m_zero_vb.handle; }

						VkQueryPool timestamps() const { return m_timestamps; }

						bool timers_on = false;
						int timer_ring = 0;
						bool timer_used[k_timers][3] = {};

						static uint32_t timer_query(int id, int ring, int end) { return static_cast<uint32_t>((id * 3 + ring) * 2 + end); }

					private:
						std::shared_ptr<vulkan::device> m_device;
						bool m_valid = false;
						device_caps m_caps;
						std::unique_ptr<commands_impl> m_cmd;
						VkQueue m_queue = VK_NULL_HANDLE;
						VkCommandBuffer m_buffer = VK_NULL_HANDLE;
						bool m_recording = false;
						bool m_second = false;
						uint64_t m_serial = 1;
						VkDeviceSize m_constant_align = 256;
						VkSemaphore m_wait = VK_NULL_HANDLE;
						VkSemaphore m_signal = VK_NULL_HANDLE;

						struct chunk
						{
								raw_buffer buffer;
								VkDeviceSize size = 0;
						};

						struct slot
						{
								VkCommandPool pool = VK_NULL_HANDLE;
								VkCommandBuffer buffers[2] = {};
								VkFence fence = VK_NULL_HANDLE;
								bool pending = false;
								uint64_t serial = 0;
								std::vector<chunk> chunks;
								size_t chunk = 0;
								VkDeviceSize used = 0;
								std::vector<VkDescriptorPool> pools;
								size_t pool_at = 0;
								std::vector<std::function<void()>> garbage;
						};

						slot m_slots[k_max_frames];
						int m_frames = 2;
						int m_slot = 0;
						VkDeviceSize m_upload_block = 0;

						void begin();
						void wait_slot(slot& s);
						// false: refused, and the device counts as lost
						bool queue_submit(VkCommandBuffer b, VkSemaphore wait, VkSemaphore signal, VkFence fence);

						// the Direct3D 11 fences the next submit waits for, and signals after a release
						struct timeline
						{
								VkSemaphore semaphore = VK_NULL_HANDLE;
								uint64_t value = 0;
						};

						std::vector<timeline> m_waits;
						std::vector<timeline> m_signals;

						PFN_vkGetMemoryWin32HandlePropertiesKHR m_handle_properties = nullptr;
						PFN_vkImportSemaphoreWin32HandleKHR m_import_semaphore = nullptr;

						struct null_image
						{
								image img;
								VkImageView view = VK_NULL_HANDLE;
						};

						null_image m_null[5]; // by texture_shape
						raw_buffer m_zero_vb;

						std::unordered_map<uint32_t, std::unique_ptr<sampler_impl>> m_samplers;
						std::unordered_map<std::string, std::unique_ptr<pipeline_impl>> m_pipelines;

						VkQueryPool m_timestamps = VK_NULL_HANDLE;
						float m_timer_ms[k_timers] = {};

						std::vector<std::string> m_notes;
				};
			} // namespace vk
		} // namespace gpu
	} // namespace display
} // namespace yurba
