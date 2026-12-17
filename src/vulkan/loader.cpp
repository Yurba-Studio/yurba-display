#include "internal.h"

namespace yurba
{
	namespace display
	{
		namespace vulkan
		{
			PFN_vkGetInstanceProcAddr loader()
			{
				static PFN_vkGetInstanceProcAddr gipa = []
				{
					HMODULE lib = LoadLibraryExW(L"vulkan-1.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
					if(!lib) lib = LoadLibraryW(L"vulkan-1.dll");

					return lib ? reinterpret_cast<PFN_vkGetInstanceProcAddr>(GetProcAddress(lib, "vkGetInstanceProcAddr")) : nullptr;
				}();
				return gipa;
			}

			void functions::load_instance(PFN_vkGetInstanceProcAddr gipa, VkInstance instance)
			{
#define YD_VK_LOAD(name) name = reinterpret_cast<PFN_##name>(gipa(instance, #name));
				YD_VK_INSTANCE_FUNCTIONS(YD_VK_LOAD)
#undef YD_VK_LOAD
			}

			void functions::load_device(VkDevice device)
			{
#define YD_VK_LOAD(name) name = reinterpret_cast<PFN_##name>(vkGetDeviceProcAddr(device, #name));
				YD_VK_DEVICE_FUNCTIONS(YD_VK_LOAD)
#undef YD_VK_LOAD
			}
		} // namespace vulkan
	} // namespace display
} // namespace yurba
