#include "internal.h"

#include <algorithm>
#include <cstring>
#include <format>

namespace yurba
{
	namespace display
	{
		namespace gpu
		{
			namespace vk
			{
				namespace
				{
					constexpr uint32_t k_first_pool_sets = 256;
					constexpr uint32_t k_max_pool_sets = 4096;

					VkDeviceSize align_up(VkDeviceSize v, VkDeviceSize a)
					{
						return (v + a - 1) & ~(a - 1);
					}

					VkBlendFactor blend_of(blend_factor f)
					{
						switch(f)
						{
						case blend_factor::zero:
							return VK_BLEND_FACTOR_ZERO;
						case blend_factor::src_alpha:
							return VK_BLEND_FACTOR_SRC_ALPHA;
						case blend_factor::inv_src_alpha:
							return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
						case blend_factor::inv_src1_color:
							return VK_BLEND_FACTOR_ONE_MINUS_SRC1_COLOR;
						case blend_factor::inv_src1_alpha:
							return VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA;
						default:
							return VK_BLEND_FACTOR_ONE;
						}
					}

					VkCompareOp compare_of(compare c)
					{
						switch(c)
						{
						case compare::never:
							return VK_COMPARE_OP_NEVER;
						case compare::greater:
							return VK_COMPARE_OP_GREATER;
						case compare::always:
							return VK_COMPARE_OP_ALWAYS;
						default:
							return VK_COMPARE_OP_LESS;
						}
					}

					VkShaderModule make_module(VkDevice dev, const std::vector<uint8_t>& code)
					{
						VkShaderModuleCreateInfo mi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
						mi.codeSize = code.size();
						mi.pCode = reinterpret_cast<const uint32_t*>(code.data());

						VkShaderModule m = VK_NULL_HANDLE;
						return vkCreateShaderModule(dev, &mi, nullptr, &m) == VK_SUCCESS ? m : VK_NULL_HANDLE;
					}
				} // namespace

				bool load_functions(const vulkan::device& d, std::string& missing)
				{
#define YURBA_GPU_VK_LOAD(name)                                                                                                            \
	name = d.proc<PFN_##name>(#name);                                                                                                      \
	if(!name)                                                                                                                              \
	{                                                                                                                                      \
		missing = #name;                                                                                                                   \
		return false;                                                                                                                      \
	}
					YURBA_GPU_VK_FUNCTIONS(YURBA_GPU_VK_LOAD)
#undef YURBA_GPU_VK_LOAD
					return true;
				}

				VkFormat vk_format(format f)
				{
					switch(f)
					{
					case format::r8_unorm:
						return VK_FORMAT_R8_UNORM;
					case format::rg8_unorm:
						return VK_FORMAT_R8G8_UNORM;
					case format::rgba8_unorm:
						return VK_FORMAT_R8G8B8A8_UNORM;
					case format::bgra8_unorm:
						return VK_FORMAT_B8G8R8A8_UNORM;
					case format::r16_unorm:
						return VK_FORMAT_R16_UNORM;
					case format::r32_float:
						return VK_FORMAT_R32_SFLOAT;
					case format::rg32_float:
						return VK_FORMAT_R32G32_SFLOAT;
					case format::rgb32_float:
						return VK_FORMAT_R32G32B32_SFLOAT;
					case format::rgba16_float:
						return VK_FORMAT_R16G16B16A16_SFLOAT;
					case format::rgba32_float:
						return VK_FORMAT_R32G32B32A32_SFLOAT;
					case format::d32_float:
						return VK_FORMAT_D32_SFLOAT;
					default:
						return VK_FORMAT_UNDEFINED;
					}
				}

				int allocator::type_for(uint32_t bits, VkMemoryPropertyFlags wanted) const
				{
					for(uint32_t i = 0; i < m_props.memoryTypeCount; ++i)
						if((bits & (1u << i)) && (m_props.memoryTypes[i].propertyFlags & wanted) == wanted) return static_cast<int>(i);

					return -1;
				}

				bool allocator::allocate_raw(int type, VkDeviceSize size, VkDeviceMemory& out, uint8_t*& mapped)
				{
					VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
					ai.allocationSize = size;
					ai.memoryTypeIndex = static_cast<uint32_t>(type);
					if(vkAllocateMemory(m_dev, &ai, nullptr, &out) != VK_SUCCESS) return false;

					mapped = nullptr;
					const bool host = (m_props.memoryTypes[type].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) != 0;
					if(host && vkMapMemory(m_dev, out, 0, VK_WHOLE_SIZE, 0, reinterpret_cast<void**>(&mapped)) != VK_SUCCESS)
					{
						vkFreeMemory(m_dev, out, nullptr);
						return false;
					}

					return true;
				}

				memory allocator::allocate(const VkMemoryRequirements& req, VkMemoryPropertyFlags wanted, bool image)
				{
					// cached and device-local are wishes
					int type = type_for(req.memoryTypeBits, wanted);
					if(type < 0 && (wanted & VK_MEMORY_PROPERTY_HOST_CACHED_BIT))
						type = type_for(req.memoryTypeBits, wanted & ~VK_MEMORY_PROPERTY_HOST_CACHED_BIT);

					if(type < 0 && (wanted & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT))
						type = type_for(req.memoryTypeBits, wanted & ~VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);

					if(type < 0) return {};

					// a big one gets memory of its own
					if(req.size > m_block_size / 2)
					{
						memory m;
						if(!allocate_raw(type, req.size, m.handle, m.mapped)) return {};

						m.size = req.size;
						return m;
					}

					auto found = std::find_if(m_pools.begin(), m_pools.end(),
					                          [&](const pool& p) { return p.type == static_cast<uint32_t>(type) && p.image == image; });
					if(found == m_pools.end())
					{
						m_pools.push_back({static_cast<uint32_t>(type), image, {}});
						found = m_pools.end() - 1;
					}

					auto take = [&](int index) -> memory
					{
						block& b = found->blocks[index];
						for(size_t i = 0; i < b.free.size(); ++i)
						{
							const range r = b.free[i];
							const VkDeviceSize at = align_up(r.offset, req.alignment);
							if(at + req.size > r.offset + r.size) continue;

							b.free.erase(b.free.begin() + static_cast<std::ptrdiff_t>(i));

							const VkDeviceSize tail = r.offset + r.size - (at + req.size);
							if(tail) b.free.insert(b.free.begin() + static_cast<std::ptrdiff_t>(i), {at + req.size, tail});

							if(at > r.offset) b.free.insert(b.free.begin() + static_cast<std::ptrdiff_t>(i), {r.offset, at - r.offset});

							memory m;
							m.handle = b.handle;
							m.offset = at;
							m.size = req.size;
							m.mapped = b.mapped ? b.mapped + at : nullptr;
							m.pool = static_cast<int>(found - m_pools.begin());
							m.block = index;
							return m;
						}

						return {};
					};

					for(int i = 0; i < static_cast<int>(found->blocks.size()); ++i)
						if(memory m = take(i)) return m;

					block b;
					if(!allocate_raw(type, m_block_size, b.handle, b.mapped)) return {};

					b.free.push_back({0, m_block_size});

					// in the place of a released one, so the others keep their index
					auto place = std::find_if(found->blocks.begin(), found->blocks.end(), [](const block& o) { return !o.handle; });
					if(place == found->blocks.end()) place = found->blocks.insert(place, block());

					*place = std::move(b);
					return take(static_cast<int>(place - found->blocks.begin()));
				}

				void allocator::free(const memory& m)
				{
					if(!m) return;

					if(m.pool < 0)
					{
						vkFreeMemory(m_dev, m.handle, nullptr);
						return;
					}

					// back into the block's free list, merged with its neighbours
					std::vector<block>& blocks = m_pools[m.pool].blocks;
					std::vector<range>& free = blocks[m.block].free;
					auto at =
						std::lower_bound(free.begin(), free.end(), m.offset, [](const range& r, VkDeviceSize o) { return r.offset < o; });
					at = free.insert(at, {m.offset, m.size});

					if(at + 1 != free.end() && at->offset + at->size == (at + 1)->offset)
					{
						at->size += (at + 1)->size;
						free.erase(at + 1);
					}

					if(at != free.begin() && (at - 1)->offset + (at - 1)->size == at->offset)
					{
						(at - 1)->size += at->size;
						free.erase(at);
					}

					// one empty block stays for what comes next
					auto empty = [this](const block& b)
					{
						return b.handle && b.free.size() == 1 && b.free[0].size == m_block_size;
					};
					if(empty(blocks[m.block]) && std::count_if(blocks.begin(), blocks.end(), empty) > 1)
					{
						vkFreeMemory(m_dev, blocks[m.block].handle, nullptr);
						blocks[m.block] = {};
					}
				}

				void allocator::release()
				{
					for(pool& p : m_pools)
						for(block& b : p.blocks)
							if(b.handle) vkFreeMemory(m_dev, b.handle, nullptr);

					m_pools.clear();
				}

				buffer_impl::~buffer_impl()
				{
					m_owner.commands_of().forget(this);
					m_owner.retire(b);
				}

				texture_impl::~texture_impl()
				{
					m_owner.commands_of().forget(this);

					for(auto& [key, v] : m_targets)
						if(v != view) m_owner.retire(v);

					m_owner.retire(view);
					if(source)
						m_owner.retire([held = std::move(source)] {});
					else
						m_owner.retire(img);
				}

				VkImageView texture_impl::target(uint32_t layer, uint32_t level)
				{
					const uint32_t key = layer << 8 | level;
					if(auto found = m_targets.find(key); found != m_targets.end()) return found->second;

					// a single-level 2D texture draws through its sampled view
					VkImageView v = VK_NULL_HANDLE;
					if(view && m_desc.kind == texture_kind::tex2d && m_desc.levels == 1)
						v = view;
					else
						v = m_owner.make_view(img, vk_format(m_desc.fmt), VK_IMAGE_VIEW_TYPE_2D, level, 1, layer, 1);

					m_targets[key] = v;
					return v;
				}

				shader_impl::~shader_impl()
				{
					const VkDevice dev = m_owner.dev;
					const VkShaderModule v = vs;
					const VkShaderModule p = ps;
					const VkDescriptorSetLayout s = set;
					const VkPipelineLayout l = layout;

					m_owner.retire(
						[dev, v, p, s, l]
						{
							if(v) vkDestroyShaderModule(dev, v, nullptr);
							if(p) vkDestroyShaderModule(dev, p, nullptr);
							if(l) vkDestroyPipelineLayout(dev, l, nullptr);
							if(s) vkDestroyDescriptorSetLayout(dev, s, nullptr);
						});
				}

				pipeline_impl::~pipeline_impl()
				{
					if(!handle) return;

					const VkDevice dev = m_owner.dev;
					const VkPipeline p = handle;
					m_owner.retire([dev, p] { vkDestroyPipeline(dev, p, nullptr); });
				}

				device_impl::device_impl(std::shared_ptr<vulkan::device> d, const device_options& o, bool shared) : m_device(std::move(d))
				{
					m_frames = static_cast<int>(std::clamp<uint32_t>(o.frame_latency, 2, k_max_frames));

					m_upload_block = std::max(1u << 17, o.upload_block);

					std::string missing;
					if(!shared && !load_functions(*m_device, missing))
					{
						m_notes.push_back("error: the Vulkan driver has no " + missing);
						return;
					}

					dev = m_device->handle();
					m_queue = m_device->queue();

					if(m_device->enabled(VK_KHR_EXTERNAL_MEMORY_WIN32_EXTENSION_NAME) &&
					   m_device->enabled(VK_KHR_EXTERNAL_SEMAPHORE_WIN32_EXTENSION_NAME))
					{
						m_handle_properties =
							m_device->proc<PFN_vkGetMemoryWin32HandlePropertiesKHR>("vkGetMemoryWin32HandlePropertiesKHR");
						m_import_semaphore = m_device->proc<PFN_vkImportSemaphoreWin32HandleKHR>("vkImportSemaphoreWin32HandleKHR");
						m_caps.open_textures = m_handle_properties && m_import_semaphore;
					}

					memory_pool.init(dev, m_device->memory(), std::max(1u << 20, o.memory_block));
					m_constant_align = std::max<VkDeviceSize>(256, m_device->properties().limits.minUniformBufferOffsetAlignment);
					m_cmd = std::make_unique<commands_impl>(*this);

					for(int i = 0; i < m_frames; ++i)
					{
						slot& s = m_slots[i];
						VkCommandPoolCreateInfo pi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
						pi.queueFamilyIndex = m_device->queue_family();
						if(vkCreateCommandPool(dev, &pi, nullptr, &s.pool) != VK_SUCCESS) return;

						VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
						ai.commandPool = s.pool;
						ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
						ai.commandBufferCount = 2;
						if(vkAllocateCommandBuffers(dev, &ai, s.buffers) != VK_SUCCESS) return;

						VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
						if(vkCreateFence(dev, &fi, nullptr, &s.fence) != VK_SUCCESS) return;
					}

					VkQueryPoolCreateInfo qi{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
					qi.queryType = VK_QUERY_TYPE_TIMESTAMP;
					qi.queryCount = k_timers * 2 * 3;
					if(vkCreateQueryPool(dev, &qi, nullptr, &m_timestamps) == VK_SUCCESS)
						vkResetQueryPool(dev, m_timestamps, 0, qi.queryCount);

					begin();

					// what units a shader reads and nothing is bound to show: zeros, of the shape the shader declares
					const VkSampleCountFlags ms_counts = m_device->properties().limits.sampledImageColorSampleCounts;
					for(int k = 0; k < 5; ++k)
					{
						const auto shape = static_cast<texture_shape>(k);

						VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
						ii.imageType = shape == texture_shape::tex3d ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D;
						ii.format = VK_FORMAT_R8G8B8A8_UNORM;
						ii.extent = {1, 1, 1};
						ii.mipLevels = 1;
						ii.arrayLayers = shape == texture_shape::cube ? 6 : 1;
						ii.samples = shape != texture_shape::tex2d_ms      ? VK_SAMPLE_COUNT_1_BIT
						             : (ms_counts & VK_SAMPLE_COUNT_4_BIT) ? VK_SAMPLE_COUNT_4_BIT
						                                                   : VK_SAMPLE_COUNT_2_BIT;
						ii.tiling = VK_IMAGE_TILING_OPTIMAL;
						ii.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
						if(shape == texture_shape::tex2d_ms) ii.usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;

						if(shape == texture_shape::cube) ii.flags = VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;

						null_image& n = m_null[k];
						if(!make_image(ii, n.img)) return;

						const VkImageViewType types[5] = {VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_VIEW_TYPE_2D_ARRAY, VK_IMAGE_VIEW_TYPE_3D,
						                                  VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_VIEW_TYPE_CUBE};
						n.view = make_view(n.img, ii.format, types[k], 0, 1, 0, ii.arrayLayers);

						m_cmd->begin_transfer();
						m_cmd->transition(n.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);

						const VkClearColorValue zero{};
						const VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, ii.arrayLayers};
						vkCmdClearColorImage(m_buffer, n.img.handle, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &zero, 1, &range);

						m_cmd->transition(n.img, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
					}

					// (0, 0, 0, 1): what an input no stream feeds reads
					if(!make_buffer(256, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
					                VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, m_zero_vb))
						return;

					const upload up = take(16, 16);
					const float zero[4] = {0.0f, 0.0f, 0.0f, 1.0f};
					std::memcpy(up.cpu, zero, sizeof(zero));

					m_cmd->begin_transfer();
					const VkBufferCopy region{up.offset, 0, sizeof(zero)};
					vkCmdCopyBuffer(m_buffer, up.buffer, m_zero_vb.handle, 1, &region);

					m_valid = true;
				}

				device_impl::~device_impl()
				{
					if(!dev) return;

					if(m_recording)
					{
						m_cmd->end_rendering();
						vkEndCommandBuffer(m_buffer);
						m_recording = false;
					}

					m_device->idle();

					m_pipelines.clear();
					for(auto& [key, s] : m_samplers)
						vkDestroySampler(dev, s->handle, nullptr);

					for(null_image& n : m_null)
					{
						if(n.view) vkDestroyImageView(dev, n.view, nullptr);
						if(n.img.handle) vkDestroyImage(dev, n.img.handle, nullptr);
						memory_pool.free(n.img.mem);
					}

					if(m_zero_vb.handle) vkDestroyBuffer(dev, m_zero_vb.handle, nullptr);

					memory_pool.free(m_zero_vb.mem);

					for(slot& s : m_slots)
					{
						for(auto& g : s.garbage)
							g();

						for(chunk& c : s.chunks)
						{
							vkDestroyBuffer(dev, c.buffer.handle, nullptr);
							memory_pool.free(c.buffer.mem);
						}

						for(VkDescriptorPool p : s.pools)
							vkDestroyDescriptorPool(dev, p, nullptr);

						if(s.fence) vkDestroyFence(dev, s.fence, nullptr);

						if(s.pool) vkDestroyCommandPool(dev, s.pool, nullptr);
					}

					if(m_timestamps) vkDestroyQueryPool(dev, m_timestamps, nullptr);

					memory_pool.release();
				}

				uint32_t device_impl::max_samples(format, uint32_t wanted) const
				{
					const VkPhysicalDeviceLimits& limits = m_device->properties().limits;
					const VkSampleCountFlags counts = limits.framebufferColorSampleCounts & limits.framebufferDepthSampleCounts;
					for(uint32_t s = std::min<uint32_t>(wanted, 8); s > 1; s /= 2)
						if(counts & s) return s;

					return 1;
				}

				void device_impl::wait_slot(slot& s)
				{
					if(s.pending)
					{
						vkWaitForFences(dev, 1, &s.fence, VK_TRUE, UINT64_MAX);
						vkResetFences(dev, 1, &s.fence);
						s.pending = false;
					}

					for(auto& g : s.garbage)
						g();

					s.garbage.clear();

					// the chunks the last use of the slot didn't reach, and what was made for one big write, aren't kept
					for(size_t i = s.chunks.size(); i-- > 0;)
					{
						chunk& c = s.chunks[i];
						if(i <= s.chunk && c.size <= m_upload_block) continue;

						vkDestroyBuffer(dev, c.buffer.handle, nullptr);
						memory_pool.free(c.buffer.mem);
						s.chunks.erase(s.chunks.begin() + static_cast<std::ptrdiff_t>(i));
					}

					s.chunk = 0;
					s.used = 0;

					for(VkDescriptorPool p : s.pools)
						vkResetDescriptorPool(dev, p, 0);

					s.pool_at = 0;
				}

				void device_impl::begin()
				{
					slot& s = m_slots[m_slot];
					wait_slot(s);

					vkResetCommandPool(dev, s.pool, 0);

					m_buffer = s.buffers[0];
					m_second = false;

					VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
					bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
					vkBeginCommandBuffer(m_buffer, &bi);

					m_recording = true;
					m_cmd->invalidate();
				}

				bool device_impl::queue_submit(VkCommandBuffer b, VkSemaphore wait, VkSemaphore signal, VkFence fence)
				{
					std::vector<VkSemaphore> waits;
					std::vector<VkSemaphore> signals;
					std::vector<VkPipelineStageFlags> stages;
					std::vector<uint64_t> wait_values;
					std::vector<uint64_t> signal_values;

					// (the window's image is only written by the copy)
					if(wait)
					{
						waits.push_back(wait);
						stages.push_back(VK_PIPELINE_STAGE_TRANSFER_BIT);
						wait_values.push_back(0);
					}

					for(const timeline& t : m_waits)
					{
						waits.push_back(t.semaphore);
						stages.push_back(VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
						wait_values.push_back(t.value);
					}

					m_waits.clear();

					if(signal)
					{
						signals.push_back(signal);
						signal_values.push_back(0);
					}

					// after the last of the frame's submits
					if(fence)
					{
						for(const timeline& t : m_signals)
						{
							signals.push_back(t.semaphore);
							signal_values.push_back(t.value);
						}

						m_signals.clear();
					}

					VkTimelineSemaphoreSubmitInfo ti{VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO};
					ti.waitSemaphoreValueCount = static_cast<uint32_t>(wait_values.size());
					ti.pWaitSemaphoreValues = wait_values.data();
					ti.signalSemaphoreValueCount = static_cast<uint32_t>(signal_values.size());
					ti.pSignalSemaphoreValues = signal_values.data();

					VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
					si.pNext = &ti;
					si.commandBufferCount = b ? 1 : 0;
					si.pCommandBuffers = &b;
					si.waitSemaphoreCount = static_cast<uint32_t>(waits.size());
					si.pWaitSemaphores = waits.data();
					si.pWaitDstStageMask = stages.data();
					si.signalSemaphoreCount = static_cast<uint32_t>(signals.size());
					si.pSignalSemaphores = signals.data();

					VkResult r;
					{
						std::lock_guard<std::mutex> guard(m_device->queue_lock());
						r = vkQueueSubmit(m_queue, 1, &si, fence);
					}

					if(r == VK_SUCCESS) return true;

					// what was recorded is gone, and the images are not in the layouts it left them in
					m_device->mark_lost();
					if(r != VK_ERROR_DEVICE_LOST) m_notes.push_back(std::format("error: vkQueueSubmit: {}", static_cast<int>(r)));

					return false;
				}

				void device_impl::submit()
				{
					if(!m_recording) return;

					m_cmd->end_rendering();
					vkEndCommandBuffer(m_buffer);

					slot& s = m_slots[m_slot];
					// a refused submit never signals the fence
					s.pending = queue_submit(m_buffer, m_wait, m_signal, s.fence);
					m_wait = m_signal = VK_NULL_HANDLE;

					// the slot's garbage may be of the frames before
					if(!s.pending) m_device->idle();

					s.serial = m_serial;
					m_recording = false;
					++m_serial;
				}

				void device_impl::split()
				{
					if(!m_recording || m_second) return;

					m_cmd->end_rendering();
					vkEndCommandBuffer(m_buffer);
					queue_submit(m_buffer, VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE);

					m_buffer = m_slots[m_slot].buffers[1];
					m_second = true;

					VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
					bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
					vkBeginCommandBuffer(m_buffer, &bi);

					m_cmd->invalidate();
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
						if(m_slots[i].pending && m_slots[i].serial == serial &&
						   vkWaitForFences(dev, 1, &m_slots[i].fence, VK_TRUE, UINT64_MAX) == VK_ERROR_DEVICE_LOST)
							m_device->mark_lost();

					return !lost();
				}

				void device_impl::wait_idle()
				{
					flush();
				}

				bool device_impl::make_buffer(VkDeviceSize size, VkBufferUsageFlags usage, VkMemoryPropertyFlags flags, raw_buffer& out)
				{
					out = {};

					VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
					bi.size = size;
					bi.usage = usage;
					bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
					if(vkCreateBuffer(dev, &bi, nullptr, &out.handle) != VK_SUCCESS) return false;

					VkMemoryRequirements req{};
					vkGetBufferMemoryRequirements(dev, out.handle, &req);

					out.mem = memory_pool.allocate(req, flags, false);
					if(!out.mem || vkBindBufferMemory(dev, out.handle, out.mem.handle, out.mem.offset) != VK_SUCCESS)
					{
						vkDestroyBuffer(dev, out.handle, nullptr);
						memory_pool.free(out.mem);
						out = {};
						return false;
					}

					return true;
				}

				bool device_impl::make_image(const VkImageCreateInfo& info, image& out)
				{
					out = {};
					if(vkCreateImage(dev, &info, nullptr, &out.handle) != VK_SUCCESS) return false;

					VkMemoryRequirements req{};
					vkGetImageMemoryRequirements(dev, out.handle, &req);

					out.mem = memory_pool.allocate(req, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, true);
					if(!out.mem || vkBindImageMemory(dev, out.handle, out.mem.handle, out.mem.offset) != VK_SUCCESS)
					{
						vkDestroyImage(dev, out.handle, nullptr);
						memory_pool.free(out.mem);
						out = {};
						return false;
					}

					out.aspect = info.format == VK_FORMAT_D32_SFLOAT ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
					return true;
				}

				VkImageView device_impl::make_view(const image& i, VkFormat f, VkImageViewType type, uint32_t first_level, uint32_t levels,
				                                   uint32_t first_layer, uint32_t layers)
				{
					VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
					vi.image = i.handle;
					vi.viewType = type;
					vi.format = f;
					vi.subresourceRange = {i.aspect, first_level, levels, first_layer, layers};

					VkImageView view = VK_NULL_HANDLE;
					return vkCreateImageView(dev, &vi, nullptr, &view) == VK_SUCCESS ? view : VK_NULL_HANDLE;
				}

				void device_impl::retire(raw_buffer& b)
				{
					if(b.handle)
					{
						const VkBuffer h = b.handle;
						const memory m = b.mem;
						retire(
							[this, h, m]
							{
								vkDestroyBuffer(dev, h, nullptr);
								memory_pool.free(m);
							});
					}

					b = {};
				}

				void device_impl::retire(image& i)
				{
					if(i.handle)
					{
						const VkImage h = i.handle;
						const memory m = i.mem;
						retire(
							[this, h, m]
							{
								vkDestroyImage(dev, h, nullptr);
								memory_pool.free(m);
							});
					}

					i = {};
				}

				void device_impl::retire(VkImageView v)
				{
					if(v) retire([this, v] { vkDestroyImageView(dev, v, nullptr); });
				}

				upload device_impl::take(VkDeviceSize size, VkDeviceSize align)
				{
					slot& s = m_slots[m_slot];
					for(;;)
					{
						if(s.chunk < s.chunks.size())
						{
							chunk& c = s.chunks[s.chunk];
							const VkDeviceSize at = align_up(s.used, align);

							if(at + size <= c.size)
							{
								s.used = at + size;
								return {c.buffer.mem.mapped + at, c.buffer.handle, at};
							}

							++s.chunk;
							s.used = 0;
							continue;
						}

						chunk c;
						c.size = std::max(m_upload_block, align_up(size, 65536));
						if(!make_buffer(c.size, VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
						                VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, c.buffer) ||
						   !c.buffer.mem.mapped)
						{
							static uint8_t scratch[1 << 16];
							return {scratch, VK_NULL_HANDLE, 0};
						}

						// a big one-off goes in front of the ring's ordinary chunks, so they keep their order
						s.chunks.insert(s.chunks.begin() + static_cast<std::ptrdiff_t>(s.chunk), std::move(c));
						s.used = 0;
					}
				}

				VkDescriptorSet device_impl::allocate_set(VkDescriptorSetLayout layout)
				{
					slot& s = m_slots[m_slot];
					bool fresh = false;
					for(;;)
					{
						if(s.pool_at < s.pools.size())
						{
							VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
							ai.descriptorPool = s.pools[s.pool_at];
							ai.descriptorSetCount = 1;
							ai.pSetLayouts = &layout;

							VkDescriptorSet set = VK_NULL_HANDLE;
							const VkResult r = vkAllocateDescriptorSets(dev, &ai, &set);
							if(r == VK_SUCCESS) return set;

							// a new pool can't take it: not a matter of room
							if(fresh) return VK_NULL_HANDLE;

							++s.pool_at;
							continue;
						}

						fresh = true;

						// each twice the one before, so a device that draws little stays small
						const uint32_t sets = std::min(k_max_pool_sets, k_first_pool_sets << std::min<size_t>(s.pools.size(), 4));
						const VkDescriptorPoolSize sizes[3] = {{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, sets * 8},
						                                       {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, sets * 16},
						                                       {VK_DESCRIPTOR_TYPE_SAMPLER, sets * 16}};
						VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
						pi.maxSets = sets;
						pi.poolSizeCount = 3;
						pi.pPoolSizes = sizes;

						VkDescriptorPool pool = VK_NULL_HANDLE;
						if(vkCreateDescriptorPool(dev, &pi, nullptr, &pool) != VK_SUCCESS) return VK_NULL_HANDLE;

						s.pools.insert(s.pools.begin() + static_cast<std::ptrdiff_t>(s.pool_at), pool);
					}
				}

				std::unique_ptr<buffer> device_impl::create_buffer(const buffer_desc& desc, const void* data)
				{
					if(desc.size == 0) return nullptr;

					auto b = std::make_unique<buffer_impl>(*this, desc);

					VkBufferUsageFlags usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
					if(desc.usage & buffer_vertex) usage |= VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
					if(desc.usage & buffer_index) usage |= VK_BUFFER_USAGE_INDEX_BUFFER_BIT;

					if(!make_buffer(align_up(desc.size, 256), usage, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, b->b)) return nullptr;

					if(data) m_cmd->write_buffer(*b, 0, data, static_cast<size_t>(desc.size));

					return b;
				}

				std::unique_ptr<texture> device_impl::create_texture(const texture_desc& desc, const void* pixels, uint32_t row_bytes)
				{
					if(desc.width == 0 || desc.height == 0 || (desc.usage & texture_shared)) return nullptr;

					texture_desc td = desc;
					const bool is3d = td.kind == texture_kind::tex3d;
					const bool depth = (td.usage & texture_depth) != 0;

					if(td.levels != 1) td.levels = full_levels(td.width, td.height, is3d ? td.depth : 1);

					td.samples = std::max(1u, td.samples);
					if(depth) td.fmt = format::d32_float;

					VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
					ii.imageType = is3d ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D;
					ii.format = vk_format(td.fmt);
					ii.extent = {td.width, td.height, is3d ? std::max(1u, td.depth) : 1u};
					ii.mipLevels = td.levels;
					ii.arrayLayers = td.kind == texture_kind::tex2d_array ? std::max(1u, td.depth) : 1u;
					ii.samples = static_cast<VkSampleCountFlagBits>(td.samples);
					ii.tiling = VK_IMAGE_TILING_OPTIMAL;
					ii.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;

					if(td.usage & texture_sampled) ii.usage |= VK_IMAGE_USAGE_SAMPLED_BIT;

					if(depth)
						ii.usage |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
					else if(td.usage & texture_render_target)
						ii.usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;

					auto t = std::make_unique<texture_impl>(*this, td);
					if(!make_image(ii, t->img)) return nullptr;

					if(td.usage & texture_sampled)
					{
						const VkImageViewType type = is3d                                   ? VK_IMAGE_VIEW_TYPE_3D
						                             : td.kind == texture_kind::tex2d_array ? VK_IMAGE_VIEW_TYPE_2D_ARRAY
						                                                                    : VK_IMAGE_VIEW_TYPE_2D;
						t->view = make_view(t->img, ii.format, type, 0, td.levels, 0, ii.arrayLayers);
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

					auto r = std::make_unique<readback_impl>(*this, desc);
					if(!make_buffer(static_cast<VkDeviceSize>(width) * height * format_bytes(fmt), VK_BUFFER_USAGE_TRANSFER_DST_BIT,
					                VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT |
					                    VK_MEMORY_PROPERTY_HOST_CACHED_BIT,
					                r->b) ||
					   !r->b.mem.mapped)
						return nullptr;

					return r;
				}

				readback_impl::~readback_impl()
				{
					m_owner.retire(b);
				}

				const uint8_t* readback_impl::map(uint32_t& pitch)
				{
					if(!m_owner.wait_serial(serial)) return nullptr;

					pitch = m_desc.width * format_bytes(m_desc.fmt);
					return b.mem.mapped;
				}

				std::unique_ptr<texture> device_impl::open_texture(HANDLE shared, const texture_desc& desc)
				{
					if(!m_caps.open_textures) return nullptr;

					const VkExternalMemoryHandleTypeFlagBits type = VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT;

					VkExternalMemoryImageCreateInfo ei{VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO};
					ei.handleTypes = type;

					VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, &ei};
					ii.imageType = VK_IMAGE_TYPE_2D;
					ii.format = vk_format(desc.fmt);
					ii.extent = {desc.width, desc.height, 1};
					ii.mipLevels = 1;
					ii.arrayLayers = 1;
					ii.samples = VK_SAMPLE_COUNT_1_BIT;
					ii.tiling = VK_IMAGE_TILING_OPTIMAL;
					ii.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
					if(desc.usage & texture_sampled) ii.usage |= VK_IMAGE_USAGE_SAMPLED_BIT;
					if(desc.usage & texture_render_target) ii.usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;

					auto t = std::make_unique<texture_impl>(*this, desc);
					if(vkCreateImage(dev, &ii, nullptr, &t->img.handle) != VK_SUCCESS) return nullptr;

					VkMemoryRequirements req{};
					vkGetImageMemoryRequirements(dev, t->img.handle, &req);

					VkMemoryWin32HandlePropertiesKHR props{VK_STRUCTURE_TYPE_MEMORY_WIN32_HANDLE_PROPERTIES_KHR};
					if(m_handle_properties(dev, type, shared, &props) != VK_SUCCESS) return nullptr;

					const int index = memory_pool.type_for(req.memoryTypeBits & props.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
					if(index < 0) return nullptr;

					VkMemoryDedicatedAllocateInfo di{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO};
					di.image = t->img.handle;

					VkImportMemoryWin32HandleInfoKHR hi{VK_STRUCTURE_TYPE_IMPORT_MEMORY_WIN32_HANDLE_INFO_KHR, &di};
					hi.handleType = type;
					hi.handle = shared;

					VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &hi};
					ai.allocationSize = req.size;
					ai.memoryTypeIndex = static_cast<uint32_t>(index);
					if(vkAllocateMemory(dev, &ai, nullptr, &t->img.mem.handle) != VK_SUCCESS) return nullptr;

					t->img.mem.size = req.size;
					if(vkBindImageMemory(dev, t->img.handle, t->img.mem.handle, 0) != VK_SUCCESS) return nullptr;

					if(desc.usage & texture_sampled) t->view = make_view(t->img, ii.format, VK_IMAGE_VIEW_TYPE_2D, 0, 1, 0, 1);

					return t;
				}

				std::unique_ptr<fence> device_impl::open_fence(HANDLE shared)
				{
					if(!m_caps.open_textures) return nullptr;

					VkSemaphoreTypeCreateInfo ti{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO};
					ti.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;

					const VkSemaphoreCreateInfo si{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, &ti};
					auto f = std::make_unique<fence_impl>(*this);
					if(vkCreateSemaphore(dev, &si, nullptr, &f->handle) != VK_SUCCESS) return nullptr;

					VkImportSemaphoreWin32HandleInfoKHR ii{VK_STRUCTURE_TYPE_IMPORT_SEMAPHORE_WIN32_HANDLE_INFO_KHR};
					ii.semaphore = f->handle;
					ii.handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_D3D12_FENCE_BIT;
					ii.handle = shared;
					if(m_import_semaphore(dev, &ii) != VK_SUCCESS) return nullptr;

					return f;
				}

				uint64_t fence_impl::value() const
				{
					uint64_t v = 0;
					vkGetSemaphoreCounterValue(m_owner.dev, handle, &v);
					return v;
				}

				fence_impl::~fence_impl()
				{
					if(!handle) return;

					const VkDevice dev = m_owner.dev;
					const VkSemaphore s = handle;
					m_owner.retire([dev, s] { vkDestroySemaphore(dev, s, nullptr); });
				}

				void device_impl::acquire(texture& t, fence& f, uint64_t value)
				{
					m_waits.push_back({static_cast<fence_impl&>(f).handle, value});
					m_cmd->hand_over(static_cast<texture_impl&>(t).img, true);
				}

				void device_impl::release(texture& t, fence& f, uint64_t value, bool now)
				{
					m_cmd->hand_over(static_cast<texture_impl&>(t).img, false);
					m_signals.push_back({static_cast<fence_impl&>(f).handle, value});
					if(now) next_frame();
				}

				std::unique_ptr<device> device_impl::share(const device_options& o)
				{
					auto made = std::make_unique<device_impl>(m_device, o, true);
					if(!made->valid()) return nullptr;

					return made;
				}

				void device_impl::publish(texture& t)
				{
					m_cmd->transition(static_cast<texture_impl&>(t).img, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
					next_frame();
				}

				std::unique_ptr<texture> device_impl::view_of(std::shared_ptr<texture> t)
				{
					auto* from = dynamic_cast<texture_impl*>(t.get());
					if(!from || !from->view || from->desc().kind != texture_kind::tex2d || from->desc().levels != 1) return nullptr;

					texture_desc d = from->desc();
					d.usage = texture_sampled;

					// the layout it is published in, never left here
					auto made = std::make_unique<texture_impl>(*this, d);
					made->img.handle = from->img.handle;
					made->img.aspect = from->img.aspect;
					made->img.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
					made->view = make_view(made->img, vk_format(d.fmt), VK_IMAGE_VIEW_TYPE_2D, 0, 1, 0, 1);
					made->source = std::move(t);
					return made;
				}

				const sampler* device_impl::get_sampler(const sampler_desc& desc)
				{
					const uint32_t key = sampler_key(desc);
					if(auto found = m_samplers.find(key); found != m_samplers.end()) return found->second.get();

					const auto filter_of = [](filter f)
					{
						return f == filter::linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
					};
					const auto mode = [](address a)
					{
						return a == address::wrap ? VK_SAMPLER_ADDRESS_MODE_REPEAT : VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
					};

					VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
					si.magFilter = filter_of(desc.mag);
					si.minFilter = filter_of(desc.min);
					si.mipmapMode = desc.mip == filter::linear ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
					si.addressModeU = mode(desc.u);
					si.addressModeV = mode(desc.v);
					si.addressModeW = mode(desc.w);

					const bool all_linear = desc.min == filter::linear && desc.mag == filter::linear && desc.mip == filter::linear;
					if(desc.anisotropy > 1 && desc.mipmapped && all_linear)
					{
						si.anisotropyEnable = VK_TRUE;
						si.maxAnisotropy = std::min<float>(desc.anisotropy, m_device->properties().limits.maxSamplerAnisotropy);
					}

					si.minLod = 0.0f;
					si.maxLod = desc.mipmapped ? VK_LOD_CLAMP_NONE : 0.0f;
					si.compareOp = VK_COMPARE_OP_NEVER;

					VkSampler s = VK_NULL_HANDLE;
					if(vkCreateSampler(dev, &si, nullptr, &s) != VK_SUCCESS) return nullptr;

					auto& made = m_samplers[key];
					made = std::make_unique<sampler_impl>(desc, s);
					return made.get();
				}

				std::unique_ptr<shader> device_impl::create_shader(const shader_desc& desc, std::string& error)
				{
					if(desc.vs.empty() || desc.ps.empty())
					{
						error = "no shader code";
						return nullptr;
					}

					stage_bindings vertex;
					stage_bindings fragment;
					std::vector<uint32_t> inputs;
					if(!reflect_spirv(desc.vs, vertex, &inputs, error) || !reflect_spirv(desc.ps, fragment, nullptr, error)) return nullptr;

					auto s = std::make_unique<shader_impl>(*this, desc);

					// one binding for what either stage reads
					std::map<uint32_t, VkDescriptorType> bindings;
					for(const stage_bindings* stage : {&vertex, &fragment})
					{
						for(size_t i = 0; i < stage->constants.size(); ++i)
						{
							bindings[stage->constants[i]] = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
							s->block_sizes[stage->constants[i]] = std::max(s->block_sizes[stage->constants[i]], stage->constant_sizes[i]);
						}

						for(size_t i = 0; i < stage->textures.size(); ++i)
						{
							bindings[k_spirv_textures + stage->textures[i]] = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
							s->shapes[stage->textures[i]] = stage->texture_shapes[i];
						}

						for(uint8_t unit : stage->sampler_units)
							bindings[k_spirv_samplers + unit] = VK_DESCRIPTOR_TYPE_SAMPLER;
					}

					for(const auto& [b, type] : bindings)
						s->bindings.push_back({b, type, 1, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, nullptr});

					// the vertex inputs SPIR-V kept, each with the attribute location that feeds it
					for(uint32_t spirv : inputs)
					{
						auto in = std::find_if(desc.inputs.begin(), desc.inputs.end(),
						                       [&](const shader_input& i) { return i.spirv_location == spirv; });
						s->inputs.push_back({spirv, in == desc.inputs.end() ? spirv : in->location});
					}

					s->vs = make_module(dev, desc.vs);
					s->ps = make_module(dev, desc.ps);

					VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
					li.bindingCount = static_cast<uint32_t>(s->bindings.size());
					li.pBindings = s->bindings.data();
					if(vkCreateDescriptorSetLayout(dev, &li, nullptr, &s->set) == VK_SUCCESS)
					{
						VkPipelineLayoutCreateInfo pi{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
						pi.setLayoutCount = 1;
						pi.pSetLayouts = &s->set;
						vkCreatePipelineLayout(dev, &pi, nullptr, &s->layout);
					}

					if(!s->vs || !s->ps || !s->set || !s->layout)
					{
						error = "Vulkan refused the shader modules or their layout";
						return nullptr;
					}

					return s;
				}

				void device_impl::forget_shader(const shader* s)
				{
					m_cmd->forget(s);
					std::erase_if(m_pipelines, [&](const auto& p) { return key_has_shader(p.first, s); });
				}

				const pipeline* device_impl::get_pipeline(const pipeline_desc& desc)
				{
					std::string key = pipeline_key(desc);
					if(auto found = m_pipelines.find(key); found != m_pipelines.end()) return found->second.get();

					const auto* program = static_cast<const shader_impl*>(desc.program);
					if(!program)
					{
						m_pipelines[std::move(key)] = nullptr;
						return nullptr;
					}

					auto p = std::make_unique<pipeline_impl>(*this, desc);

					// each input from the stream with its attribute, or from the zero buffer after the streams
					const uint32_t zero_binding = static_cast<uint32_t>(desc.streams.size());
					std::vector<VkVertexInputAttributeDescription> attributes;
					for(const auto& [spirv, location] : program->inputs)
					{
						VkVertexInputAttributeDescription a{spirv, zero_binding, VK_FORMAT_R32G32B32A32_SFLOAT, 0};

						bool found = false;
						for(size_t s = 0; s < desc.streams.size() && !found; ++s)
							for(const vertex_attribute& attr : desc.streams[s].attributes)
								if(attr.location == location)
								{
									a.binding = static_cast<uint32_t>(s);
									a.format = vk_format(attr.fmt);
									a.offset = attr.offset;

									found = true;
									break;
								}

						if(!found) p->needs_zero = true;

						attributes.push_back(a);
					}

					std::vector<VkVertexInputBindingDescription> bindings;
					for(size_t s = 0; s < desc.streams.size(); ++s)
						bindings.push_back({static_cast<uint32_t>(s), desc.streams[s].stride,
						                    desc.streams[s].per_instance ? VK_VERTEX_INPUT_RATE_INSTANCE : VK_VERTEX_INPUT_RATE_VERTEX});

					if(p->needs_zero) bindings.push_back({zero_binding, 0, VK_VERTEX_INPUT_RATE_VERTEX});

					VkPipelineShaderStageCreateInfo stages[2]{};
					for(int i = 0; i < 2; ++i)
					{
						stages[i].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
						stages[i].stage = i == 0 ? VK_SHADER_STAGE_VERTEX_BIT : VK_SHADER_STAGE_FRAGMENT_BIT;
						stages[i].module = i == 0 ? program->vs : program->ps;
						stages[i].pName = "main";
					}

					VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
					vi.vertexBindingDescriptionCount = static_cast<uint32_t>(bindings.size());
					vi.pVertexBindingDescriptions = bindings.data();
					vi.vertexAttributeDescriptionCount = static_cast<uint32_t>(attributes.size());
					vi.pVertexAttributeDescriptions = attributes.data();

					VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
					ia.topology =
						desc.prim == topology::triangle_strip ? VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

					VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
					vp.viewportCount = 1;
					vp.scissorCount = 1;

					VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
					rs.depthClampEnable = desc.depth_clip ? VK_FALSE : VK_TRUE;
					rs.polygonMode = desc.wireframe ? VK_POLYGON_MODE_LINE : VK_POLYGON_MODE_FILL;
					rs.cullMode = desc.cull_back ? VK_CULL_MODE_BACK_BIT : VK_CULL_MODE_NONE;
					rs.frontFace = VK_FRONT_FACE_CLOCKWISE;
					rs.lineWidth = 1.0f;

					const uint32_t samples = std::max(1u, desc.samples);
					VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
					ms.rasterizationSamples = static_cast<VkSampleCountFlagBits>(samples);
					ms.alphaToCoverageEnable = desc.blend.alpha_to_coverage && samples > 1 ? VK_TRUE : VK_FALSE;

					const bool has_depth = desc.depth_format != format::unknown;
					const bool depth_on = desc.depth_test && has_depth;
					VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
					ds.depthTestEnable = depth_on ? VK_TRUE : VK_FALSE;
					ds.depthWriteEnable = depth_on && desc.depth_write ? VK_TRUE : VK_FALSE;
					ds.depthCompareOp = compare_of(desc.depth_compare);

					VkPipelineColorBlendAttachmentState att{};
					att.colorWriteMask =
						VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
					att.blendEnable = desc.blend.enabled ? VK_TRUE : VK_FALSE;
					att.srcColorBlendFactor = blend_of(desc.blend.src);
					att.dstColorBlendFactor = blend_of(desc.blend.dst);
					att.srcAlphaBlendFactor = blend_of(desc.blend.src_alpha);
					att.dstAlphaBlendFactor = blend_of(desc.blend.dst_alpha);

					const VkBlendOp ops[] = {VK_BLEND_OP_ADD, VK_BLEND_OP_MIN, VK_BLEND_OP_MAX};
					att.colorBlendOp = ops[static_cast<int>(desc.blend.op)];
					att.alphaBlendOp = att.colorBlendOp;

					VkPipelineColorBlendAttachmentState atts[k_max_targets];
					for(auto& a : atts)
						a = att;

					VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
					cb.attachmentCount = desc.target_count;
					cb.pAttachments = atts;

					const VkDynamicState dynamics[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
					VkPipelineDynamicStateCreateInfo dy{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
					dy.dynamicStateCount = 2;
					dy.pDynamicStates = dynamics;

					VkFormat formats[k_max_targets]{};
					for(uint32_t i = 0; i < desc.target_count; ++i)
						formats[i] = vk_format(desc.targets[i]);

					VkPipelineRenderingCreateInfo ri{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
					ri.colorAttachmentCount = desc.target_count;
					ri.pColorAttachmentFormats = formats;
					ri.depthAttachmentFormat = has_depth ? VK_FORMAT_D32_SFLOAT : VK_FORMAT_UNDEFINED;

					VkGraphicsPipelineCreateInfo pi{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
					pi.pNext = &ri;
					pi.stageCount = 2;
					pi.pStages = stages;
					pi.pVertexInputState = &vi;
					pi.pInputAssemblyState = &ia;
					pi.pViewportState = &vp;
					pi.pRasterizationState = &rs;
					pi.pMultisampleState = &ms;
					pi.pDepthStencilState = &ds;
					pi.pColorBlendState = &cb;
					pi.pDynamicState = &dy;
					pi.layout = program->layout;

					if(const VkResult r = vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &pi, nullptr, &p->handle); r != VK_SUCCESS)
					{
						p->handle = VK_NULL_HANDLE;
						m_notes.push_back(
							std::format("error: Vulkan refused a pipeline of {} ({})", program->desc().name, static_cast<int>(r)));
						m_pipelines[std::move(key)] = nullptr;
						return nullptr;
					}

					p->depth_writes = depth_on && desc.depth_write;

					pipeline_impl* out = p.get();
					m_pipelines[std::move(key)] = std::move(p);
					return out;
				}

				std::unique_ptr<swap_chain> device_impl::create_swap_chain(HWND window, uint32_t width, uint32_t height,
				                                                           const swap_chain_options& options)
				{
					vulkan::surface_options so;
					so.buffers = std::max(3u, options.buffers);

					auto s = vulkan::surface::create(m_device, window, static_cast<int>(width), static_cast<int>(height), so);
					if(!s) return nullptr;

					return std::make_unique<swap_chain_impl>(*this, std::move(s), width, height);
				}

				// A ring of 3 frames: a frame's timestamps are read 3 frames later, when the GPU is long done with them; their
				// queries are reset on the CPU before the ring slot is written again.
				void device_impl::timers_new_frame(bool enabled)
				{
					if(!m_timestamps) return;

					timers_on = enabled;
					if(!enabled) return;

					timer_ring = (timer_ring + 1) % 3;
					const int ring = timer_ring;
					const double period = m_device->properties().limits.timestampPeriod; // ns a tick

					for(int i = 0; i < k_timers; ++i)
					{
						m_timer_ms[i] = 0.0f;
						if(!timer_used[i][ring]) continue;

						uint64_t t[2] = {};
						if(vkGetQueryPoolResults(dev, m_timestamps, timer_query(i, ring, 0), 2, sizeof(t), t, sizeof(uint64_t),
						                         VK_QUERY_RESULT_64_BIT) == VK_SUCCESS &&
						   t[1] >= t[0])
							m_timer_ms[i] = static_cast<float>(static_cast<double>(t[1] - t[0]) * period / 1.0e6);

						timer_used[i][ring] = false;
					}

					vkResetQueryPool(dev, m_timestamps, timer_query(0, ring, 0), k_timers * 2);
				}

				std::vector<std::string> device_impl::debug_messages()
				{
					std::vector<std::string> out = std::move(m_notes);
					m_notes.clear();
					return out;
				}

				swap_chain_impl::~swap_chain_impl()
				{
					// (the surface's semaphores may still be waited on)
					m_owner.wait_idle();
					m_owner.display_device()->idle();
				}

				bool swap_chain_impl::resize(uint32_t width, uint32_t height)
				{
					m_owner.flush();
					m_owner.display_device()->idle();

					m_surface->resize(static_cast<int>(width), static_cast<int>(height));

					m_width = width;
					m_height = height;
					return true;
				}

				void swap_chain_impl::copy_from(texture& frame, bool flip_rows)
				{
					auto& f = static_cast<texture_impl&>(frame);
					m_acquired = false;

					if(!f.img.handle || m_surface->width() <= 0 || m_surface->height() <= 0) return;

					// the frame's work goes to the GPU while the image is acquired
					m_owner.split();

					vulkan::frame image;
					if(m_surface->acquire(image) != vulkan::frame_result::ok) return;

					commands_impl& c = m_owner.commands_of();
					c.begin_transfer();
					c.transition(f.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);

					const VkCommandBuffer cmd = m_owner.cmd_buffer();
					auto barrier = [&](VkImageLayout from, VkImageLayout to)
					{
						VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
						b.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
						b.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
						b.oldLayout = from;
						b.newLayout = to;
						b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
						b.image = image.image;
						b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
						vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0,
						                     nullptr, 1, &b);
					};

					// (what the image had is dropped)
					barrier(VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);

					const int32_t w = static_cast<int32_t>(f.desc().width);
					const int32_t h = static_cast<int32_t>(f.desc().height);
					VkImageBlit blit{};
					blit.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
					blit.srcOffsets[0] = {0, flip_rows ? h : 0, 0};
					blit.srcOffsets[1] = {w, flip_rows ? 0 : h, 1};
					blit.dstSubresource = blit.srcSubresource;
					blit.dstOffsets[1] = {m_surface->width(), m_surface->height(), 1};
					vkCmdBlitImage(cmd, f.img.handle, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, image.image,
					               VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_NEAREST);

					barrier(VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);

					m_owner.set_present(image.acquired, image.ready);
					m_acquired = true;
				}

				present_result swap_chain_impl::present(bool vsync)
				{
					m_surface->set_vsync(vsync);
					if(!m_acquired) return m_owner.lost() ? present_result::lost : present_result::ok;

					m_acquired = false;
					switch(m_surface->present())
					{
					case vulkan::frame_result::lost:
						m_owner.display_device()->mark_lost();
						return present_result::lost;
					case vulkan::frame_result::failed:
						return present_result::failed;
					default:
						return present_result::ok;
					}
				}
			} // namespace vk

			std::unique_ptr<device> create_vulkan(const device_options& o)
			{
				vulkan::device::options dopt;
				dopt.adapter_luid = o.adapter_luid;
				dopt.choice = o.choice;
				dopt.optional_extensions = {VK_KHR_EXTERNAL_MEMORY_WIN32_EXTENSION_NAME, VK_KHR_EXTERNAL_SEMAPHORE_WIN32_EXTENSION_NAME};

				auto d = vulkan::device::create(dopt);
				if(!d) return nullptr;

				auto made = std::make_unique<vk::device_impl>(std::move(d), o);
				if(!made->valid()) return nullptr;

				return made;
			}
		} // namespace gpu
	} // namespace display
} // namespace yurba
