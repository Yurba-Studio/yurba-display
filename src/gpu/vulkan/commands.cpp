#include "internal.h"

#include <algorithm>
#include <cstring>
#include <type_traits>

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
					uint64_t token(const void* handle)
					{
						return reinterpret_cast<uint64_t>(handle);
					}

					template<class H>
					uint64_t token(H handle)
						requires(!std::is_pointer_v<H>)
					{
						return static_cast<uint64_t>(handle);
					}

					VkImageLayout sampled_layout(const texture_impl& t)
					{
						return t.depth() ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
					}
				} // namespace

				void commands_impl::invalidate()
				{
					m_rendering = false;
					m_last_pipeline = VK_NULL_HANDLE;
					m_viewport_dirty = true;
					m_last_scissor = {{-1, -1}, {0, 0}};
					m_last_writes.clear();
					m_last_set = VK_NULL_HANDLE;
				}

				void commands_impl::forget(const texture_impl* t)
				{
					for(unit& u : m_units)
						if(u.tex == t) u = {};

					bool used = m_targets.depth.tex == t;
					for(uint32_t i = 0; i < m_targets.count; ++i)
						used = used || m_targets.color[i].tex == t;

					if(used)
					{
						end_rendering();
						m_targets = {};
					}

					m_last_writes.clear();
				}

				void commands_impl::forget(const buffer_impl* b)
				{
					for(stream& s : m_streams)
						if(s.buffer == b) s = {};

					if(m_index == b) m_index = nullptr;
				}

				void commands_impl::forget(const shader* s)
				{
					if(m_pipeline && m_pipeline->desc().program == s) m_pipeline = nullptr;
				}

				void commands_impl::set_targets(const targets& t)
				{
					m_targets = t;
				}

				void commands_impl::set_viewport(const viewport& v)
				{
					m_viewport = v;
					m_viewport_dirty = true;
				}

				void commands_impl::set_scissor(const RECT& r)
				{
					m_scissor = r;
				}

				void commands_impl::set_pipeline(const pipeline* p)
				{
					m_pipeline = static_cast<const pipeline_impl*>(p);
				}

				void commands_impl::set_vertex_buffer(uint32_t stream, const buffer* b, uint64_t offset)
				{
					if(stream < k_vertex_streams)
						m_streams[stream] = {const_cast<buffer_impl*>(static_cast<const buffer_impl*>(b)), offset};
				}

				void commands_impl::set_index_buffer(const buffer* b)
				{
					m_index = const_cast<buffer_impl*>(static_cast<const buffer_impl*>(b));
				}

				void commands_impl::set_constants(uint32_t slot, const void* data, size_t size)
				{
					if(slot >= k_constant_slots) return;

					constants& c = m_constants[slot];
					c.serial = 0;
					c.size = 0;

					if(!data || size == 0)
					{
						c.bytes.clear();
						return;
					}

					size = std::min(size, k_max_constants); // a shader sees no more
					c.bytes.assign(static_cast<const uint8_t*>(data), static_cast<const uint8_t*>(data) + size);
					constants_at(slot, 0);
				}

				// Where the slot's bytes are for this frame: copied into the ring when set, and again in each later frame. What
				// the bytes don't cover of the size the shader reads is zeros, as on Direct3D.
				upload commands_impl::constants_at(uint32_t slot, size_t size)
				{
					constants& c = m_constants[slot];
					if(c.bytes.empty())
					{
						if(m_zero_serial != m_owner.serial() || !m_zero.buffer)
						{
							m_zero = m_owner.take(k_max_constants, m_owner.constant_align());
							std::memset(m_zero.cpu, 0, k_max_constants);
							m_zero_serial = m_owner.serial();
						}

						return m_zero;
					}

					const size_t wanted = (std::max(c.bytes.size(), std::min(size, k_max_constants)) + 255) & ~static_cast<size_t>(255);
					if(c.serial != m_owner.serial() || !c.at.buffer || c.size < wanted)
					{
						c.at = m_owner.take(wanted, m_owner.constant_align());
						std::memcpy(c.at.cpu, c.bytes.data(), c.bytes.size());
						std::memset(c.at.cpu + c.bytes.size(), 0, wanted - c.bytes.size());

						c.size = wanted;
						c.serial = m_owner.serial();
					}

					return c.at;
				}

				void commands_impl::set_texture(uint32_t unit, const texture* t, const sampler* s)
				{
					if(unit >= k_texture_units) return;

					m_units[unit] = {const_cast<texture_impl*>(static_cast<const texture_impl*>(t)), static_cast<const sampler_impl*>(s)};
				}

				void commands_impl::full_barrier()
				{
					VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
					mb.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
					mb.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
					vkCmdPipelineBarrier(m_owner.cmd_buffer(), VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1,
					                     &mb, 0, nullptr, 0, nullptr);
				}

				void commands_impl::end_rendering()
				{
					if(!m_rendering) return;

					vkCmdEndRendering(m_owner.cmd_buffer());
					m_rendering = false;
				}

				void commands_impl::begin_transfer()
				{
					end_rendering();
					if(m_transfer) return;

					full_barrier();
					m_transfer = true;
					++m_stretch;
				}

				void commands_impl::transition(image& i, VkImageLayout layout)
				{
					if(!i.handle || i.layout == layout) return;

					end_rendering();

					VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
					b.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
					b.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
					b.oldLayout = i.layout;
					b.newLayout = layout;
					b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
					b.image = i.handle;
					b.subresourceRange = {i.aspect, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS};
					vkCmdPipelineBarrier(m_owner.cmd_buffer(), VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0,
					                     nullptr, 0, nullptr, 1, &b);

					i.layout = layout;
				}

				void commands_impl::hand_over(image& i, bool take)
				{
					end_rendering();

					// the layout changes apart from the owner, or both sides would have to name the same change
					if(!take) transition(i, VK_IMAGE_LAYOUT_GENERAL);

					VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
					b.srcAccessMask = take ? 0 : VK_ACCESS_MEMORY_WRITE_BIT;
					b.dstAccessMask = take ? VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT : 0;
					b.oldLayout = b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
					b.srcQueueFamilyIndex = take ? VK_QUEUE_FAMILY_EXTERNAL : m_owner.display_device()->queue_family();
					b.dstQueueFamilyIndex = take ? m_owner.display_device()->queue_family() : VK_QUEUE_FAMILY_EXTERNAL;
					b.image = i.handle;
					b.subresourceRange = {i.aspect, 0, 1, 0, 1};
					vkCmdPipelineBarrier(m_owner.cmd_buffer(), VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0,
					                     nullptr, 0, nullptr, 1, &b);

					i.layout = VK_IMAGE_LAYOUT_GENERAL;
				}

				bool commands_impl::target_size(uint32_t& width, uint32_t& height) const
				{
					const target_view* first = m_targets.count && m_targets.color[0].tex ? &m_targets.color[0]
					                           : m_targets.depth.tex                     ? &m_targets.depth
					                                                                     : nullptr;
					if(!first) return false;

					width = std::max(1u, first->tex->desc().width >> first->level);
					height = std::max(1u, first->tex->desc().height >> first->level);
					return true;
				}

				void commands_impl::ensure_rendering(bool read_only_depth)
				{
					std::array<VkImageView, k_max_targets + 1> views{};
					for(uint32_t i = 0; i < m_targets.count; ++i)
						if(auto* t = static_cast<texture_impl*>(m_targets.color[i].tex))
							views[i] = t->target(m_targets.color[i].layer, m_targets.color[i].level);

					auto* depth = static_cast<texture_impl*>(m_targets.depth.tex);
					if(depth) views[k_max_targets] = depth->target(0, 0);

					if(m_rendering && views == m_rendering_views && read_only_depth == m_rendering_read_only) return;

					end_rendering();

					for(uint32_t i = 0; i < m_targets.count; ++i)
						if(auto* t = static_cast<texture_impl*>(m_targets.color[i].tex))
							transition(t->img, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);

					const VkImageLayout depth_layout = read_only_depth ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL
					                                                   : VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
					if(depth) transition(depth->img, depth_layout);

					if(m_transfer)
					{
						full_barrier();
						m_transfer = false;
					}

					VkRenderingAttachmentInfo colors[k_max_targets]{};
					for(uint32_t i = 0; i < m_targets.count; ++i)
					{
						colors[i].sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
						colors[i].imageView = views[i];
						colors[i].imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
						colors[i].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
						colors[i].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
					}

					VkRenderingAttachmentInfo depth_info{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
					depth_info.imageView = views[k_max_targets];
					depth_info.imageLayout = depth_layout;
					depth_info.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
					depth_info.storeOp = VK_ATTACHMENT_STORE_OP_STORE;

					uint32_t width = 0;
					uint32_t height = 0;
					target_size(width, height);

					VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
					ri.renderArea = {{0, 0}, {width, height}};
					ri.layerCount = 1;
					ri.colorAttachmentCount = m_targets.count;
					ri.pColorAttachments = colors;
					ri.pDepthAttachment = depth ? &depth_info : nullptr;
					vkCmdBeginRendering(m_owner.cmd_buffer(), &ri);

					m_rendering = true;
					m_rendering_views = views;
					m_rendering_read_only = read_only_depth;
				}

				bool commands_impl::prepare()
				{
					const pipeline_impl* p = m_pipeline;
					if(!p || !p->handle) return false;

					const auto* program = static_cast<const shader_impl*>(p->desc().program);
					uint32_t width = 0;
					uint32_t height = 0;
					if(!program || !target_size(width, height) || m_viewport.width <= 0.0f || m_viewport.height <= 0.0f) return false;

					// (Vulkan always scissors: off is the whole target)
					VkRect2D rect{{0, 0}, {width, height}};
					if(p->desc().scissor)
					{
						const LONG l = std::max<LONG>(m_scissor.left, 0);
						const LONG t = std::max<LONG>(m_scissor.top, 0);
						const LONG r = std::min<LONG>(m_scissor.right, static_cast<LONG>(width));
						const LONG b = std::min<LONG>(m_scissor.bottom, static_cast<LONG>(height));

						// nothing passes
						if(r <= l || b <= t) return false;

						rect = {{l, t}, {static_cast<uint32_t>(r - l), static_cast<uint32_t>(b - t)}};
					}

					// What the shader samples. A texture that is also a target reads nothing; a depth that is only tested is read
					// in the read-only layout it is tested in.
					bool read_only = false;
					VkImageView views[k_texture_units]{};
					for(const VkDescriptorSetLayoutBinding& b : program->bindings)
					{
						if(b.descriptorType != VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE) continue;

						const uint32_t u = b.binding - k_spirv_textures;
						views[u] = m_owner.null_view(program->shapes[u]);

						texture_impl* tex = m_units[u].tex;
						if(!tex || !tex->view) continue;

						bool use = true;
						if(tex == m_targets.depth.tex)
						{
							if(p->depth_writes)
								use = false;
							else
								read_only = true;
						}
						else
						{
							for(uint32_t i = 0; i < m_targets.count; ++i)
								if(tex == m_targets.color[i].tex) use = false;
						}

						if(!use) continue;

						views[u] = tex->view;

						if(tex != m_targets.depth.tex) transition(tex->img, sampled_layout(*tex));
					}

					// (buffers written by copies: the barrier before rendering covers them)
					ensure_rendering(read_only);

					const VkCommandBuffer cmd = m_owner.cmd_buffer();
					if(p->handle != m_last_pipeline)
					{
						vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p->handle);
						m_last_pipeline = p->handle;
					}

					// the set, written again only when what it holds changed
					const size_t n = program->bindings.size();
					VkDescriptorBufferInfo buffers[k_constant_slots]{};
					VkDescriptorImageInfo images[k_texture_units * 2]{};
					VkWriteDescriptorSet writes[k_constant_slots + k_texture_units * 2]{};
					uint64_t tokens[(k_constant_slots + k_texture_units * 2) * 2 + 1];
					size_t token_count = 0;
					size_t buffer_count = 0;
					size_t image_count = 0;

					tokens[token_count++] = token(program->set);

					for(size_t i = 0; i < n; ++i)
					{
						const VkDescriptorSetLayoutBinding& b = program->bindings[i];

						VkWriteDescriptorSet& w = writes[i];
						w.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
						w.dstBinding = b.binding;
						w.descriptorCount = 1;
						w.descriptorType = b.descriptorType;

						if(b.descriptorType == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER)
						{
							const uint32_t size = (std::max<uint32_t>(program->block_sizes[b.binding], 16) + 15) & ~15u;
							const upload at = constants_at(b.binding, size);

							VkDescriptorBufferInfo& info = buffers[buffer_count++];
							info = {at.buffer, at.offset, size};
							w.pBufferInfo = &info;

							tokens[token_count++] = token(info.buffer);
							tokens[token_count++] = info.offset;
						}
						else if(b.descriptorType == VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE)
						{
							const uint32_t u = b.binding - k_spirv_textures;
							const texture_impl* tex = m_units[u].tex;

							VkDescriptorImageInfo& info = images[image_count++];
							info.imageView = views[u];
							info.imageLayout = tex && views[u] == tex->view ? tex->img.layout : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
							w.pImageInfo = &info;

							tokens[token_count++] = token(info.imageView);
							tokens[token_count++] = static_cast<uint64_t>(info.imageLayout);
						}
						else
						{
							const uint32_t u = b.binding - k_spirv_samplers;
							const sampler_impl* smp = m_units[u].tex ? m_units[u].smp : nullptr;
							if(!smp) smp = static_cast<const sampler_impl*>(m_owner.get_sampler({}));

							VkDescriptorImageInfo& info = images[image_count++];
							info.sampler = smp ? smp->handle : VK_NULL_HANDLE;
							w.pImageInfo = &info;

							tokens[token_count++] = token(info.sampler);
						}
					}

					if(!m_last_set || m_last_writes.size() != token_count ||
					   !std::equal(tokens, tokens + token_count, m_last_writes.begin()))
					{
						const VkDescriptorSet set = m_owner.allocate_set(program->set);
						if(!set) return false;

						for(size_t i = 0; i < n; ++i)
							writes[i].dstSet = set;

						if(n) vkUpdateDescriptorSets(m_owner.dev, static_cast<uint32_t>(n), writes, 0, nullptr);

						vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, program->layout, 0, 1, &set, 0, nullptr);

						m_last_set = set;
						m_last_writes.assign(tokens, tokens + token_count);
					}

					if(m_viewport_dirty)
					{
						const VkViewport vp{m_viewport.x,      m_viewport.y,         m_viewport.width,
						                    m_viewport.height, m_viewport.min_depth, m_viewport.max_depth};
						vkCmdSetViewport(cmd, 0, 1, &vp);

						m_viewport_dirty = false;
					}

					if(std::memcmp(&rect, &m_last_scissor, sizeof(rect)) != 0)
					{
						vkCmdSetScissor(cmd, 0, 1, &rect);

						m_last_scissor = rect;
					}

					VkBuffer vbs[k_vertex_streams + 1];
					VkDeviceSize offsets[k_vertex_streams + 1]{};
					uint32_t count = 0;

					for(size_t s = 0; s < p->desc().streams.size() && count < k_vertex_streams; ++s)
					{
						const buffer_impl* b = m_streams[count].buffer;
						const bool real = b && b->b.handle;

						vbs[count] = real ? b->b.handle : m_owner.zero_vertex();
						offsets[count] = real ? m_streams[count].offset : 0;
						++count;
					}

					// every vertex reads the same (0, 0, 0, 1)
					if(p->needs_zero) vbs[count++] = m_owner.zero_vertex();

					if(count) vkCmdBindVertexBuffers(cmd, 0, count, vbs, offsets);

					if(m_index && m_index->b.handle) vkCmdBindIndexBuffer(cmd, m_index->b.handle, 0, VK_INDEX_TYPE_UINT32);

					return true;
				}

				void commands_impl::draw(uint32_t vertex_count, uint32_t instance_count, uint32_t first_vertex, uint32_t first_instance)
				{
					if(vertex_count == 0 || instance_count == 0 || !prepare()) return;

					vkCmdDraw(m_owner.cmd_buffer(), vertex_count, instance_count, first_vertex, first_instance);
				}

				void commands_impl::draw_indexed(uint32_t index_count, uint32_t instance_count, uint32_t first_index,
				                                 uint32_t first_instance)
				{
					if(index_count == 0 || instance_count == 0 || !m_index || !prepare()) return;

					vkCmdDrawIndexed(m_owner.cmd_buffer(), index_count, instance_count, first_index, 0, first_instance);
				}

				void commands_impl::clear(const float color[4], float depth, const RECT* rect)
				{
					uint32_t width = 0;
					uint32_t height = 0;
					if(!target_size(width, height)) return;

					VkRect2D r{{0, 0}, {width, height}};
					if(rect)
					{
						const LONG l = std::max<LONG>(rect->left, 0);
						const LONG t = std::max<LONG>(rect->top, 0);
						const LONG rr = std::min<LONG>(rect->right, static_cast<LONG>(width));
						const LONG bb = std::min<LONG>(rect->bottom, static_cast<LONG>(height));
						if(rr <= l || bb <= t) return;

						r = {{l, t}, {static_cast<uint32_t>(rr - l), static_cast<uint32_t>(bb - t)}};
					}

					ensure_rendering(false);

					VkClearAttachment atts[k_max_targets + 1]{};
					uint32_t count = 0;

					for(uint32_t i = 0; i < m_targets.count; ++i)
					{
						if(!m_targets.color[i].tex) continue;

						atts[count].aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
						atts[count].colorAttachment = i;
						std::memcpy(atts[count].clearValue.color.float32, color, sizeof(float) * 4);
						++count;
					}

					if(m_targets.depth.tex)
					{
						atts[count].aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
						atts[count].clearValue.depthStencil = {depth, 0};
						++count;
					}

					const VkClearRect cr{r, 0, 1};
					if(count) vkCmdClearAttachments(m_owner.cmd_buffer(), count, atts, 1, &cr);
				}

				void commands_impl::write_buffer(buffer& b, uint64_t offset, const void* data, size_t size)
				{
					auto& impl = static_cast<buffer_impl&>(b);
					if(!impl.b.handle || !data || size == 0 || offset + size > impl.desc().size) return;

					const upload up = m_owner.take(size, 16);
					if(!up.buffer) return;

					std::memcpy(up.cpu, data, size);

					begin_transfer();

					// copies between two barriers run in any order: one more where they meet
					const VkDeviceSize end = offset + size;
					if(impl.stretch == m_stretch && offset < impl.written_to && end > impl.written_from)
					{
						full_barrier();
						++m_stretch;
					}

					const bool more = impl.stretch == m_stretch;
					impl.written_from = more ? std::min<VkDeviceSize>(impl.written_from, offset) : offset;
					impl.written_to = more ? std::max(impl.written_to, end) : end;
					impl.stretch = m_stretch;

					const VkBufferCopy region{up.offset, offset, size};
					vkCmdCopyBuffer(m_owner.cmd_buffer(), up.buffer, impl.b.handle, 1, &region);
				}

				void commands_impl::write_texture(texture& t, uint32_t layer, uint32_t level, const box& region, const void* data,
				                                  uint32_t row_bytes)
				{
					auto& impl = static_cast<texture_impl&>(t);
					if(!data || !impl.img.handle || region.width == 0 || region.height == 0 || region.depth == 0) return;

					const uint32_t bytes = region.width * format_bytes(impl.desc().fmt);
					const size_t rows = static_cast<size_t>(region.height) * region.depth;

					const upload up = m_owner.take(static_cast<VkDeviceSize>(bytes) * rows, 16);
					if(!up.buffer) return;

					const auto* src = static_cast<const uint8_t*>(data);
					if(row_bytes == bytes)
						std::memcpy(up.cpu, src, bytes * rows);
					else
						for(size_t row = 0; row < rows; ++row)
							std::memcpy(up.cpu + row * bytes, src + row * row_bytes, bytes);

					begin_transfer();

					// (two writes may meet at the same pixels)
					if(impl.desc().levels == 1 && impl.img.layout == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL) full_barrier();
					transition(impl.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);

					const bool is3d = impl.desc().kind == texture_kind::tex3d;
					VkBufferImageCopy copy{};
					copy.bufferOffset = up.offset;
					copy.imageSubresource = {impl.img.aspect, level, is3d ? 0 : layer, 1};
					copy.imageOffset = {static_cast<int32_t>(region.x), static_cast<int32_t>(region.y), static_cast<int32_t>(region.z)};
					copy.imageExtent = {region.width, region.height, region.depth};
					vkCmdCopyBufferToImage(m_owner.cmd_buffer(), up.buffer, impl.img.handle, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1,
					                       &copy);
				}

				void commands_impl::copy_texture(texture& dst, uint32_t x, uint32_t y, texture& src, const box& region)
				{
					auto& to = static_cast<texture_impl&>(dst);
					auto& from = static_cast<texture_impl&>(src);

					begin_transfer();

					if(to.img.layout == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL) full_barrier();
					transition(from.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
					transition(to.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);

					VkImageCopy copy{};
					copy.srcSubresource = {from.img.aspect, 0, 0, 1};
					copy.srcOffset = {static_cast<int32_t>(region.x), static_cast<int32_t>(region.y), 0};
					copy.dstSubresource = {to.img.aspect, 0, 0, 1};
					copy.dstOffset = {static_cast<int32_t>(x), static_cast<int32_t>(y), 0};
					copy.extent = {region.width, region.height, 1};
					vkCmdCopyImage(m_owner.cmd_buffer(), from.img.handle, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, to.img.handle,
					               VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
				}

				void commands_impl::copy_texture(readback& dst, uint32_t x, uint32_t y, texture& src, const box& region)
				{
					auto& to = static_cast<readback_impl&>(dst);
					auto& from = static_cast<texture_impl&>(src);
					begin_transfer();
					transition(from.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);

					VkBufferImageCopy copy{};
					copy.bufferOffset = (static_cast<VkDeviceSize>(y) * to.desc().width + x) * format_bytes(to.desc().fmt);
					copy.bufferRowLength = to.desc().width;
					copy.imageSubresource = {from.img.aspect, 0, 0, 1};
					copy.imageOffset = {static_cast<int32_t>(region.x), static_cast<int32_t>(region.y), 0};
					copy.imageExtent = {region.width, region.height, 1};
					vkCmdCopyImageToBuffer(m_owner.cmd_buffer(), from.img.handle, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, to.b.handle, 1,
					                       &copy);

					VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
					mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
					mb.dstAccessMask = VK_ACCESS_HOST_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
					vkCmdPipelineBarrier(m_owner.cmd_buffer(), VK_PIPELINE_STAGE_TRANSFER_BIT,
					                     VK_PIPELINE_STAGE_HOST_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
					to.serial = m_owner.serial();
				}

				void commands_impl::resolve(texture& dst, texture& src)
				{
					auto& to = static_cast<texture_impl&>(dst);
					auto& from = static_cast<texture_impl&>(src);
					const uint32_t width = dst.desc().width;
					const uint32_t height = dst.desc().height;

					if(!from.depth())
					{
						begin_transfer();

						if(to.img.layout == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL) full_barrier();
						transition(from.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
						transition(to.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);

						VkImageResolve r{};
						r.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
						r.dstSubresource = r.srcSubresource;
						r.extent = {width, height, 1};
						vkCmdResolveImage(m_owner.cmd_buffer(), from.img.handle, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, to.img.handle,
						                  VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &r);
						return;
					}

					// depth: rendering that resolves sample 0 into the single-sampled one
					end_rendering();
					transition(from.img, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
					transition(to.img, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);

					if(m_transfer)
					{
						full_barrier();
						m_transfer = false;
					}

					VkRenderingAttachmentInfo a{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
					a.imageView = from.target(0, 0);
					a.imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
					a.resolveMode = VK_RESOLVE_MODE_SAMPLE_ZERO_BIT;
					a.resolveImageView = to.target(0, 0);
					a.resolveImageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
					a.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
					a.storeOp = VK_ATTACHMENT_STORE_OP_STORE;

					VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
					ri.renderArea = {{0, 0}, {width, height}};
					ri.layerCount = 1;
					ri.pDepthAttachment = &a;

					vkCmdBeginRendering(m_owner.cmd_buffer(), &ri);
					vkCmdEndRendering(m_owner.cmd_buffer());
				}

				bool commands_impl::read_texture(texture& t, uint32_t layer, const box& region, void* out)
				{
					auto& impl = static_cast<texture_impl&>(t);
					const texture_desc& d = impl.desc();
					if(!out || !impl.img.handle || region.width == 0 || region.height == 0 || region.x + region.width > d.width ||
					   region.y + region.height > d.height)
						return false;

					const uint32_t pixel = format_bytes(d.fmt);
					const VkDeviceSize size = static_cast<VkDeviceSize>(region.width) * region.height * pixel;

					raw_buffer readback;
					if(!m_owner.make_buffer(size, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
					                        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT |
					                            VK_MEMORY_PROPERTY_HOST_CACHED_BIT,
					                        readback))
						return false;

					if(!readback.mem.mapped)
					{
						m_owner.retire(readback);
						return false;
					}

					begin_transfer();
					transition(impl.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);

					VkBufferImageCopy copy{};
					copy.imageSubresource = {impl.img.aspect, 0, layer, 1};
					copy.imageOffset = {static_cast<int32_t>(region.x), static_cast<int32_t>(region.y), 0};
					copy.imageExtent = {region.width, region.height, 1};
					vkCmdCopyImageToBuffer(m_owner.cmd_buffer(), impl.img.handle, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback.handle, 1,
					                       &copy);

					// the copy seen by the CPU
					VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
					mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
					mb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
					vkCmdPipelineBarrier(m_owner.cmd_buffer(), VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0,
					                     nullptr, 0, nullptr);

					m_owner.flush();

					const bool ok = !m_owner.lost();
					if(ok) std::memcpy(out, readback.mem.mapped, static_cast<size_t>(size));

					m_owner.retire(readback);
					return ok;
				}

				void commands_impl::timer_begin(int id)
				{
					device_impl& o = m_owner;
					if(!o.timers_on || id < 0 || id >= device_impl::k_timers || !o.timestamps()) return;

					vkCmdWriteTimestamp(o.cmd_buffer(), VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, o.timestamps(),
					                    device_impl::timer_query(id, o.timer_ring, 0));
				}

				void commands_impl::timer_end(int id)
				{
					device_impl& o = m_owner;
					if(!o.timers_on || id < 0 || id >= device_impl::k_timers || !o.timestamps()) return;

					vkCmdWriteTimestamp(o.cmd_buffer(), VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, o.timestamps(),
					                    device_impl::timer_query(id, o.timer_ring, 1));
					o.timer_used[id][o.timer_ring] = true;
				}
			} // namespace vk
		} // namespace gpu
	} // namespace display
} // namespace yurba
