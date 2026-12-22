#include "internal.h"
#include <algorithm>

namespace yurba
{
	namespace display
	{
		namespace vulkan
		{
			namespace
			{
				VkPresentModeKHR present_mode(const std::vector<VkPresentModeKHR>& modes, bool vsync)
				{
					auto has = [&](VkPresentModeKHR m)
					{
						return std::find(modes.begin(), modes.end(), m) != modes.end();
					};

					if(vsync) return VK_PRESENT_MODE_FIFO_KHR;

					// IMMEDIATE first: some drivers hold MAILBOX to the refresh rate
					if(has(VK_PRESENT_MODE_IMMEDIATE_KHR)) return VK_PRESENT_MODE_IMMEDIATE_KHR;
					if(has(VK_PRESENT_MODE_MAILBOX_KHR)) return VK_PRESENT_MODE_MAILBOX_KHR;
					return VK_PRESENT_MODE_FIFO_KHR;
				}

				VkCompositeAlphaFlagBitsKHR composite_alpha(VkCompositeAlphaFlagsKHR supported)
				{
					for(auto a : {VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR, VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR,
					              VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR, VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR})
						if(supported & a) return a;

					return VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
				}
			} // namespace

			struct surface::impl
			{
					std::shared_ptr<device> dev;
					const functions* f = nullptr;
					surface_options opt;
					VkSurfaceKHR surf = VK_NULL_HANDLE;
					VkSwapchainKHR swap = VK_NULL_HANDLE;
					VkFormat format = VK_FORMAT_UNDEFINED;
					VkColorSpaceKHR space = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
					std::vector<VkImage> images;
					std::vector<VkImageView> views;
					// one ready semaphore per image; acquire semaphores go round a ring one longer than the images
					std::vector<VkSemaphore> acquired;
					std::vector<VkSemaphore> ready;
					uint32_t next_acquired = 0;
					uint32_t current = UINT32_MAX;
					int want_w = 1;
					int want_h = 1;
					int width = 0;
					int height = 0;
					bool vsync = true;
					bool made_vsync = true;
					// remake the swap chain at the next acquire()
					bool stale = false;
					uint32_t generation = 0;
					color_mode color = color_mode::sdr;
					// what set_color() asked for, used at the next remake
					color_mode want_color = color_mode::sdr;
					bool have_meta = false;
					hdr_metadata meta;

					VkDevice vk() const { return dev->handle(); }

					~impl()
					{
						if(!dev) return;

						dev->idle();
						drop_images();

						for(VkSemaphore s : acquired)
							f->vkDestroySemaphore(vk(), s, nullptr);

						for(VkSemaphore s : ready)
							f->vkDestroySemaphore(vk(), s, nullptr);

						if(swap) f->vkDestroySwapchainKHR(vk(), swap, nullptr);
						if(surf) f->vkDestroySurfaceKHR(dev->instance(), surf, nullptr);
					}

					void drop_images()
					{
						for(VkImageView v : views)
							f->vkDestroyImageView(vk(), v, nullptr);

						views.clear();
						images.clear();
					}

					VkSemaphore semaphore()
					{
						VkSemaphoreCreateInfo si{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
						VkSemaphore s = VK_NULL_HANDLE;
						f->vkCreateSemaphore(vk(), &si, nullptr, &s);
						return s;
					}

					frame_result failure(VkResult r)
					{
						if(r != VK_ERROR_DEVICE_LOST) return frame_result::failed;

						dev->mark_lost();
						return frame_result::lost;
					}

					// sdr: the format asked for in sRGB, else B8G8R8A8_UNORM, else the first offered. Other modes: a format and
					// colour space made for them, or false. check: only see whether it's offered.
					bool pick_format(color_mode c, bool check = false)
					{
						uint32_t n = 0;
						f->vkGetPhysicalDeviceSurfaceFormatsKHR(dev->physical(), surf, &n, nullptr);

						std::vector<VkSurfaceFormatKHR> formats(n);
						f->vkGetPhysicalDeviceSurfaceFormatsKHR(dev->physical(), surf, &n, formats.data());

						if(formats.empty()) return false;

						auto find = [&](VkFormat want, VkColorSpaceKHR in) -> const VkSurfaceFormatKHR*
						{
							for(const auto& fmt : formats)
								if(fmt.format == want && fmt.colorSpace == in) return &fmt;

							return nullptr;
						};

						const VkSurfaceFormatKHR* pick = nullptr;
						const VkColorSpaceKHR srgb = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;

						switch(c)
						{
						case color_mode::sdr:
							pick = find(opt.format, srgb);
							if(!pick) pick = find(VK_FORMAT_B8G8R8A8_UNORM, srgb);
							if(!pick) pick = &formats[0];
							break;

						case color_mode::sdr10:
						case color_mode::hdr10:
						{
							const VkColorSpaceKHR in = c == color_mode::hdr10 ? VK_COLOR_SPACE_HDR10_ST2084_EXT : srgb;
							pick = find(VK_FORMAT_A2B10G10R10_UNORM_PACK32, in);
							if(!pick) pick = find(VK_FORMAT_A2R10G10B10_UNORM_PACK32, in);
							break;
						}

						case color_mode::scrgb:
							pick = find(VK_FORMAT_R16G16B16A16_SFLOAT, VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT);
							break;
						}

						if(!pick || check) return pick != nullptr;

						format = pick->format;
						space = pick->colorSpace;
						color = c;
						return true;
					}

					bool apply_meta()
					{
						if(!have_meta || !swap || !f->vkSetHdrMetadataEXT) return false;

						VkHdrMetadataEXT h{VK_STRUCTURE_TYPE_HDR_METADATA_EXT};
						h.displayPrimaryRed = {0.708f, 0.292f};
						h.displayPrimaryGreen = {0.170f, 0.797f};
						h.displayPrimaryBlue = {0.131f, 0.046f};
						h.whitePoint = {0.3127f, 0.3290f};
						h.maxLuminance = meta.max_luminance;
						h.minLuminance = meta.min_luminance;
						h.maxContentLightLevel = meta.max_content_light;
						h.maxFrameAverageLightLevel = meta.max_frame_average;

						f->vkSetHdrMetadataEXT(vk(), 1, &swap, &h);
						return true;
					}

					VkExtent2D extent_for(const VkSurfaceCapabilitiesKHR& caps) const
					{
						// UINT32_MAX means the window takes whatever size the swap chain has
						if(caps.currentExtent.width != UINT32_MAX) return caps.currentExtent;

						return {std::clamp(uint32_t(want_w), caps.minImageExtent.width, caps.maxImageExtent.width),
						        std::clamp(uint32_t(want_h), caps.minImageExtent.height, caps.maxImageExtent.height)};
					}

					std::vector<VkPresentModeKHR> present_modes() const
					{
						uint32_t n = 0;
						f->vkGetPhysicalDeviceSurfacePresentModesKHR(dev->physical(), surf, &n, nullptr);
						std::vector<VkPresentModeKHR> modes(n);
						f->vkGetPhysicalDeviceSurfacePresentModesKHR(dev->physical(), surf, &n, modes.data());
						return modes;
					}

					bool make_views()
					{
						uint32_t n = 0;
						f->vkGetSwapchainImagesKHR(vk(), swap, &n, nullptr);
						images.resize(n);
						f->vkGetSwapchainImagesKHR(vk(), swap, &n, images.data());

						for(VkImage image : images)
						{
							VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
							vi.image = image;
							vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
							vi.format = format;
							vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};

							VkImageView v = VK_NULL_HANDLE;
							if(f->vkCreateImageView(vk(), &vi, nullptr, &v) != VK_SUCCESS) return false;
							views.push_back(v);
						}

						while(ready.size() < images.size())
							ready.push_back(semaphore());
						while(acquired.size() < images.size() + 1)
							acquired.push_back(semaphore());

						return true;
					}

					// A swap chain for the current size and vsync setting; skip while the window has no area.
					frame_result make()
					{
						VkSurfaceCapabilitiesKHR caps{};
						VkResult r = f->vkGetPhysicalDeviceSurfaceCapabilitiesKHR(dev->physical(), surf, &caps);
						if(r != VK_SUCCESS) return failure(r);

						const VkExtent2D extent = extent_for(caps);
						if(!extent.width || !extent.height) return frame_result::skip;

						if(want_color != color && !pick_format(want_color)) want_color = color;

						uint32_t count = std::max(caps.minImageCount, opt.buffers);
						if(caps.maxImageCount) count = std::min(count, caps.maxImageCount);

						const bool identity = caps.supportedTransforms & VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;

						VkSwapchainCreateInfoKHR ci{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
						ci.surface = surf;
						ci.minImageCount = count;
						ci.imageFormat = format;
						ci.imageColorSpace = space;
						ci.imageExtent = extent;
						ci.imageArrayLayers = 1;
						ci.imageUsage = opt.usage & caps.supportedUsageFlags;
						ci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
						ci.preTransform = identity ? VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR : caps.currentTransform;
						ci.compositeAlpha = composite_alpha(caps.supportedCompositeAlpha);
						ci.presentMode = present_mode(present_modes(), vsync);
						ci.clipped = VK_TRUE;
						ci.oldSwapchain = swap;

						// the old images may still be in use
						dev->idle();

						VkSwapchainKHR made = VK_NULL_HANDLE;
						r = f->vkCreateSwapchainKHR(vk(), &ci, nullptr, &made);

						drop_images();
						if(swap) f->vkDestroySwapchainKHR(vk(), swap, nullptr);
						swap = made;

						if(r != VK_SUCCESS) return failure(r);
						if(!make_views()) return frame_result::failed;

						width = int(extent.width);
						height = int(extent.height);
						made_vsync = vsync;
						stale = false;
						current = UINT32_MAX;
						generation++;

						apply_meta();
						return frame_result::ok;
					}
			};

			surface::surface() : m(new impl)
			{
			}

			surface::~surface() = default;

			std::unique_ptr<surface> surface::create(std::shared_ptr<device> dev, HWND hwnd, int width, int height,
			                                         const surface_options& o)
			{
				if(!dev || !hwnd) return nullptr;

				std::unique_ptr<surface> s(new surface);
				auto& m = *s->m;
				m.dev = std::move(dev);
				m.f = &m.dev->m->f;
				m.opt = o;
				m.want_w = std::max(1, width);
				m.want_h = std::max(1, height);
				m.vsync = o.vsync;

				VkWin32SurfaceCreateInfoKHR si{VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR};
				si.hinstance = GetModuleHandleW(nullptr);
				si.hwnd = hwnd;
				if(m.f->vkCreateWin32SurfaceKHR(m.dev->instance(), &si, nullptr, &m.surf) != VK_SUCCESS) return nullptr;

				VkBool32 supported = VK_FALSE;
				m.f->vkGetPhysicalDeviceSurfaceSupportKHR(m.dev->physical(), m.dev->queue_family(), m.surf, &supported);
				if(!supported || !m.pick_format(o.color)) return nullptr;

				m.want_color = o.color;

				// a window with no area yet gets its swap chain at the first acquire() that can make one
				const frame_result r = m.make();
				if(r == frame_result::lost || r == frame_result::failed) return nullptr;

				return s;
			}

			void surface::resize(int width, int height)
			{
				m->want_w = std::max(1, width);
				m->want_h = std::max(1, height);

				if(m->want_w != m->width || m->want_h != m->height) m->stale = true;
			}

			void surface::set_vsync(bool vsync)
			{
				m->vsync = vsync;
				if(vsync != m->made_vsync) m->stale = true;
			}

			frame_result surface::acquire(frame& out, uint64_t timeout_ns)
			{
				if(m->dev->lost()) return frame_result::lost;

				// a second try after the swap chain went out of date
				for(int attempt = 0; attempt < 2; attempt++)
				{
					if(m->stale || !m->swap || m->images.empty())
					{
						const frame_result r = m->make();
						if(r != frame_result::ok) return r;
					}

					VkSemaphore s = m->acquired[m->next_acquired];
					uint32_t index = 0;
					const VkResult r = m->f->vkAcquireNextImageKHR(m->vk(), m->swap, timeout_ns, s, VK_NULL_HANDLE, &index);

					if(r == VK_ERROR_OUT_OF_DATE_KHR)
					{
						m->stale = true;
						continue;
					}

					if(r == VK_TIMEOUT || r == VK_NOT_READY) return frame_result::skip;
					if(r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR) return m->failure(r);

					// suboptimal still shows; the swap chain is remade next time
					if(r == VK_SUBOPTIMAL_KHR) m->stale = true;

					m->next_acquired = (m->next_acquired + 1) % uint32_t(m->acquired.size());
					m->current = index;
					out = {index, m->images[index], m->views[index], s, m->ready[index]};
					return frame_result::ok;
				}

				return frame_result::skip;
			}

			frame_result surface::present()
			{
				if(m->current == UINT32_MAX) return frame_result::failed;

				VkPresentInfoKHR pi{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
				pi.waitSemaphoreCount = 1;
				pi.pWaitSemaphores = &m->ready[m->current];
				pi.swapchainCount = 1;
				pi.pSwapchains = &m->swap;
				pi.pImageIndices = &m->current;

				VkResult r;
				{
					std::lock_guard<std::mutex> guard(m->dev->queue_lock());
					r = m->f->vkQueuePresentKHR(m->dev->queue(), &pi);
				}

				m->current = UINT32_MAX;

				if(r == VK_ERROR_OUT_OF_DATE_KHR || r == VK_SUBOPTIMAL_KHR)
				{
					m->stale = true;
					return frame_result::ok;
				}

				return r == VK_SUCCESS ? frame_result::ok : m->failure(r);
			}

			int surface::width() const
			{
				return m->width;
			}

			int surface::height() const
			{
				return m->height;
			}

			VkFormat surface::format() const
			{
				return m->format;
			}

			VkSwapchainKHR surface::handle() const
			{
				return m->swap;
			}

			uint32_t surface::image_count() const
			{
				return uint32_t(m->images.size());
			}

			VkImage surface::image(uint32_t i) const
			{
				return i < m->images.size() ? m->images[i] : VK_NULL_HANDLE;
			}

			VkImageView surface::view(uint32_t i) const
			{
				return i < m->views.size() ? m->views[i] : VK_NULL_HANDLE;
			}

			uint32_t surface::generation() const
			{
				return m->generation;
			}

			color_mode surface::color() const
			{
				return m->color;
			}

			VkColorSpaceKHR surface::color_space() const
			{
				return m->space;
			}

			bool surface::set_color(color_mode c)
			{
				if(c == m->want_color) return true;
				if(!m->pick_format(c, true)) return false;

				m->want_color = c;
				m->stale = true;
				return true;
			}

			bool surface::set_hdr_metadata(const hdr_metadata& md)
			{
				if(!m->f->vkSetHdrMetadataEXT) return false;

				m->meta = md;
				m->have_meta = true;

				if(m->swap) m->apply_meta();
				return true;
			}

			const std::shared_ptr<device>& surface::owner() const
			{
				return m->dev;
			}
		} // namespace vulkan
	} // namespace display
} // namespace yurba
