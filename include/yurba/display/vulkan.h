#pragma once

#include "gpu.h"
#ifndef VK_USE_PLATFORM_WIN32_KHR
#define VK_USE_PLATFORM_WIN32_KHR
#endif
#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#include <vulkan/vulkan.h>
#include <memory>
#include <mutex>
#include <vector>

namespace yurba
{
	namespace display
	{
		namespace vulkan
		{
			class surface;

			// An instance, the chosen GPU, a device and one queue for graphics, compute and present.
			class device
			{
				public:
					struct options
					{
							// Tried first: the GPU's LUID, or 0.
							uint64_t adapter_luid = 0;
							display::gpu_preference choice = display::gpu_preference::display;
							// The lowest Vulkan version the GPU must support.
							uint32_t api_version = VK_API_VERSION_1_3;
							// A GPU missing one of these is skipped. VK_KHR_swapchain is always added.
							std::vector<const char*> required_extensions;
							// Enabled where present; check with enabled().
							std::vector<const char*> optional_extensions;
							std::vector<const char*> instance_extensions;
							// Null enables every feature the GPU has up to api_version, except robust buffer access.
							const VkPhysicalDeviceFeatures2* features = nullptr;
							const char* application = "YurbaDisplay";
					};

					// vulkan-1.dll is loaded here, at run time: null without a driver or a suitable GPU.
					// YURBA_D3D_DEBUG=1 or YURBA_VK_DEBUG=1 turns on the validation layer where it's installed; its messages go to
					// stderr and the debugger.
					static std::shared_ptr<device> create(const options& o);

					static std::shared_ptr<device> create() { return create(options()); }

					~device();
					device(const device&) = delete;
					device& operator=(const device&) = delete;

					VkInstance instance() const;
					VkPhysicalDevice physical() const;
					VkDevice handle() const;
					VkQueue queue() const;
					// held around every use of the queue when several threads submit
					std::mutex& queue_lock() const;
					uint32_t queue_family() const;
					// For loading the functions the program calls.
					PFN_vkGetInstanceProcAddr instance_proc() const;
					// A device function, or an instance one; null if neither exists.
					PFN_vkVoidFunction proc(const char* name) const;

					template<class F>
					F proc(const char* name) const
					{
						return reinterpret_cast<F>(proc(name));
					}

					const VkPhysicalDeviceProperties& properties() const;
					const VkPhysicalDeviceMemoryProperties& memory() const;
					// Same value as the DXGI adapter's LUID; 0 if the driver doesn't report it.
					uint64_t adapter_luid() const;
					bool enabled(const char* extension) const;
					bool validation() const;
					uint32_t validation_errors() const;
					// Set when a call returned VK_ERROR_DEVICE_LOST: make a new device and new surfaces.
					bool lost() const;
					void mark_lost();
					void idle();

					struct impl;

				private:
					friend class surface;
					device();
					std::unique_ptr<impl> m;
			};

			struct surface_options
			{
					// The driver may give more.
					uint32_t buffers = 3;
					// For color_mode::sdr: used if the surface supports it, else B8G8R8A8_UNORM, else the first format offered.
					VkFormat format = VK_FORMAT_B8G8R8A8_UNORM;
					// Other modes pick their own format and colour space; create() fails if the surface doesn't offer them.
					color_mode color = color_mode::sdr;
					VkImageUsageFlags usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
					// false: frames aren't held to the refresh rate and may tear.
					bool vsync = true;
			};

			enum class frame_result
			{
				ok,
				skip, // the window is minimized or has no area
				lost, // the device is gone: make a new device and a new surface
				failed,
			};

			// The image to draw into. Wait on acquired before writing it, signal ready with the last submit that writes it,
			// and leave it in VK_IMAGE_LAYOUT_PRESENT_SRC_KHR. It arrives in the layout it was presented in (UNDEFINED the
			// first time).
			struct frame
			{
					uint32_t index = 0;
					VkImage image = VK_NULL_HANDLE;
					VkImageView view = VK_NULL_HANDLE;
					VkSemaphore acquired = VK_NULL_HANDLE;
					VkSemaphore ready = VK_NULL_HANDLE;
			};

			// A swap chain that remakes itself when the window size or the vsync setting changes.
			class surface
			{
				public:
					static std::unique_ptr<surface> create(std::shared_ptr<device> dev, HWND hwnd, int width, int height,
					                                       const surface_options& o = surface_options());
					~surface();
					surface(const surface&) = delete;
					surface& operator=(const surface&) = delete;

					// Takes effect at the next acquire().
					void resize(int width, int height);
					void set_vsync(bool vsync);
					frame_result acquire(frame& out, uint64_t timeout_ns = UINT64_MAX);
					// Shows the image acquired last.
					frame_result present();

					int width() const;
					int height() const;
					VkFormat format() const;
					VkSwapchainKHR handle() const;
					uint32_t image_count() const;
					VkImage image(uint32_t i) const;
					VkImageView view(uint32_t i) const;
					// Goes up each time the swap chain is remade; views and framebuffers of the images must be remade then too,
					// and pipelines if format() changed.
					uint32_t generation() const;
					// Takes effect at the next acquire(); false if the surface doesn't offer the mode.
					bool set_color(color_mode c);
					color_mode color() const;
					VkColorSpaceKHR color_space() const;
					// Kept across swap chain remakes. False without VK_EXT_hdr_metadata.
					bool set_hdr_metadata(const hdr_metadata& m);
					const std::shared_ptr<device>& owner() const;

					struct impl;

				private:
					surface();
					std::unique_ptr<impl> m;
			};
		} // namespace vulkan
	} // namespace display
} // namespace yurba
