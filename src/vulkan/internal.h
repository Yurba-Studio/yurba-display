#pragma once

#include <yurba/display/vulkan.h>
#include <atomic>
#include <string>
#include <vector>

namespace yurba
{
	namespace display
	{
		namespace vulkan
		{
			// clang-format off
#define YD_VK_INSTANCE_FUNCTIONS(X)                                                                                \
	X(vkDestroyInstance) X(vkEnumeratePhysicalDevices) X(vkGetPhysicalDeviceProperties)                            \
	X(vkGetPhysicalDeviceProperties2) X(vkGetPhysicalDeviceFeatures2) X(vkGetPhysicalDeviceQueueFamilyProperties)  \
	X(vkGetPhysicalDeviceMemoryProperties) X(vkEnumerateDeviceExtensionProperties) X(vkCreateDevice)               \
	X(vkGetDeviceProcAddr) X(vkGetPhysicalDeviceWin32PresentationSupportKHR) X(vkCreateWin32SurfaceKHR)            \
	X(vkDestroySurfaceKHR) X(vkGetPhysicalDeviceSurfaceSupportKHR) X(vkGetPhysicalDeviceSurfaceCapabilitiesKHR)    \
	X(vkGetPhysicalDeviceSurfaceFormatsKHR) X(vkGetPhysicalDeviceSurfacePresentModesKHR)                           \
	X(vkCreateDebugUtilsMessengerEXT) X(vkDestroyDebugUtilsMessengerEXT)
#define YD_VK_DEVICE_FUNCTIONS(X)                                                                                  \
	X(vkDestroyDevice) X(vkGetDeviceQueue) X(vkDeviceWaitIdle) X(vkCreateSwapchainKHR) X(vkDestroySwapchainKHR)     \
	X(vkGetSwapchainImagesKHR) X(vkAcquireNextImageKHR) X(vkQueuePresentKHR) X(vkCreateImageView)                  \
	X(vkDestroyImageView) X(vkCreateSemaphore) X(vkDestroySemaphore) X(vkSetHdrMetadataEXT)
			// clang-format on

			// The functions the library itself calls.
			struct functions
			{
#define YD_VK_FIELD(name) PFN_##name name = nullptr;
					YD_VK_INSTANCE_FUNCTIONS(YD_VK_FIELD)
					YD_VK_DEVICE_FUNCTIONS(YD_VK_FIELD)
#undef YD_VK_FIELD

					void load_instance(PFN_vkGetInstanceProcAddr gipa, VkInstance instance);
					void load_device(VkDevice device);
			};

			// vkGetInstanceProcAddr of vulkan-1.dll, loaded on first use; null without a Vulkan driver.
			PFN_vkGetInstanceProcAddr loader();

			struct device::impl
			{
					PFN_vkGetInstanceProcAddr gipa = nullptr;
					functions f;
					VkInstance instance = VK_NULL_HANDLE;
					VkDebugUtilsMessengerEXT messenger = VK_NULL_HANDLE;
					VkPhysicalDevice physical = VK_NULL_HANDLE;
					uint32_t family = 0;
					VkDevice dev = VK_NULL_HANDLE;
					VkQueue queue = VK_NULL_HANDLE;
					VkPhysicalDeviceProperties props{};
					VkPhysicalDeviceMemoryProperties mem{};
					uint64_t luid = 0;
					std::vector<std::string> extensions;
					bool validation = false;
					std::atomic<uint32_t> errors{0};
					std::atomic<bool> lost{false};
					std::mutex queue_lock;

					~impl();
					bool make_instance(const options& o);
					bool pick_physical(const options& o, std::vector<const char*>& extensions);
					bool make_device(const options& o, const std::vector<const char*>& extensions);
					uint64_t luid_of(VkPhysicalDevice p) const;
			};
		} // namespace vulkan
	} // namespace display
} // namespace yurba
