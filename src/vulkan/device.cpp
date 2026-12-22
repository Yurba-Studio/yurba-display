#include "internal.h"
#include "../common/adapter.h"
#include <algorithm>
#include <cstdio>
#include <cstring>

namespace yurba
{
	namespace display
	{
		namespace vulkan
		{
			namespace
			{
				const char* const validation_layer = "VK_LAYER_KHRONOS_validation";

				bool has(const std::vector<VkExtensionProperties>& list, const char* name)
				{
					for(const auto& e : list)
						if(std::strcmp(e.extensionName, name) == 0) return true;

					return false;
				}

				template<class T, class F>
				std::vector<T> enumerate(F get)
				{
					uint32_t n = 0;
					get(&n, nullptr);

					std::vector<T> v(n);
					get(&n, v.data());
					v.resize(n);

					return v;
				}

				VKAPI_ATTR VkBool32 VKAPI_CALL on_message(VkDebugUtilsMessageSeverityFlagBitsEXT severity, VkDebugUtilsMessageTypeFlagsEXT,
				                                          const VkDebugUtilsMessengerCallbackDataEXT* data, void* errors)
				{
					const bool error = severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
					if(error) ++*static_cast<std::atomic<uint32_t>*>(errors);

					std::string text =
						std::string(error ? "[Vulkan error] " : "[Vulkan] ") + (data && data->pMessage ? data->pMessage : "") + "\n";

					std::fputs(text.c_str(), stderr);
					OutputDebugStringA(text.c_str());

					return VK_FALSE;
				}

				// Lower is better: the GPU the program named, then the one the Direct3D parts would pick, then by kind.
				int rank(VkPhysicalDeviceType type, uint64_t luid, uint64_t named, uint64_t chosen, gpu_preference choice)
				{
					if(named && luid == named) return 0;
					if(chosen && luid == chosen) return 1;

					const bool discrete = type == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU;
					const bool integrated = type == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU;

					if(choice == gpu_preference::high_performance) return discrete ? 2 : integrated ? 3 : 4;
					if(choice == gpu_preference::low_power) return integrated ? 2 : discrete ? 3 : 4;
					return discrete || integrated ? 2 : 4;
				}

				uint64_t luid_of_adapter(IDXGIAdapter1* a)
				{
					DXGI_ADAPTER_DESC1 desc{};
					return a && SUCCEEDED(a->GetDesc1(&desc)) ? detail::luid_of(desc.AdapterLuid) : 0;
				}
			} // namespace

			device::impl::~impl()
			{
				if(dev)
				{
					f.vkDeviceWaitIdle(dev);
					f.vkDestroyDevice(dev, nullptr);
				}

				if(messenger) f.vkDestroyDebugUtilsMessengerEXT(instance, messenger, nullptr);
				if(instance) f.vkDestroyInstance(instance, nullptr);
			}

			uint64_t device::impl::luid_of(VkPhysicalDevice p) const
			{
				VkPhysicalDeviceIDProperties id{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
				VkPhysicalDeviceProperties2 p2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &id};

				f.vkGetPhysicalDeviceProperties2(p, &p2);

				if(!id.deviceLUIDValid) return 0;

				LUID l;
				std::memcpy(&l, id.deviceLUID, sizeof(l));
				return detail::luid_of(l);
			}

			bool device::impl::make_instance(const options& o)
			{
				auto enum_version = reinterpret_cast<PFN_vkEnumerateInstanceVersion>(gipa(nullptr, "vkEnumerateInstanceVersion"));
				auto create_instance = reinterpret_cast<PFN_vkCreateInstance>(gipa(nullptr, "vkCreateInstance"));
				auto enum_ext =
					reinterpret_cast<PFN_vkEnumerateInstanceExtensionProperties>(gipa(nullptr, "vkEnumerateInstanceExtensionProperties"));
				auto enum_layers =
					reinterpret_cast<PFN_vkEnumerateInstanceLayerProperties>(gipa(nullptr, "vkEnumerateInstanceLayerProperties"));

				uint32_t version = VK_API_VERSION_1_0;
				if(enum_version) enum_version(&version);

				if(!create_instance || !enum_ext || version < o.api_version) return false;

				const auto available =
					enumerate<VkExtensionProperties>([&](uint32_t* n, VkExtensionProperties* p) { enum_ext(nullptr, n, p); });

				std::vector<const char*> wanted = {VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_WIN32_SURFACE_EXTENSION_NAME};
				wanted.insert(wanted.end(), o.instance_extensions.begin(), o.instance_extensions.end());

				for(const char* e : wanted)
					if(!has(available, e)) return false;

				// HDR colour spaces for surfaces
				if(has(available, VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME))
					wanted.push_back(VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME);

				std::vector<const char*> layers;
				const bool debug = detail::debug_layer_wanted() || detail::env_on("YURBA_VK_DEBUG");
				if(debug && enum_layers && has(available, VK_EXT_DEBUG_UTILS_EXTENSION_NAME))
				{
					const auto all = enumerate<VkLayerProperties>(enum_layers);
					validation =
						std::any_of(all.begin(), all.end(), [](const auto& l) { return std::strcmp(l.layerName, validation_layer) == 0; });

					if(validation)
					{
						layers.push_back(validation_layer);
						wanted.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
					}
				}

				VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
				app.pApplicationName = o.application;
				app.pEngineName = "YurbaDisplay";
				app.apiVersion = o.api_version;

				VkInstanceCreateInfo ci{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
				ci.pApplicationInfo = &app;
				ci.enabledExtensionCount = uint32_t(wanted.size());
				ci.ppEnabledExtensionNames = wanted.data();
				ci.enabledLayerCount = uint32_t(layers.size());
				ci.ppEnabledLayerNames = layers.data();

				if(create_instance(&ci, nullptr, &instance) != VK_SUCCESS) return false;
				f.load_instance(gipa, instance);

				if(validation && f.vkCreateDebugUtilsMessengerEXT)
				{
					VkDebugUtilsMessengerCreateInfoEXT mi{VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT};
					mi.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
					mi.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
					                 VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
					mi.pfnUserCallback = &on_message;
					mi.pUserData = &errors;

					f.vkCreateDebugUtilsMessengerEXT(instance, &mi, nullptr, &messenger);
				}

				return true;
			}

			// The first GPU, in order of preference, with the version, the extensions and a queue that can draw and present.
			bool device::impl::pick_physical(const options& o, std::vector<const char*>& extensions)
			{
				auto gpus =
					enumerate<VkPhysicalDevice>([&](uint32_t* n, VkPhysicalDevice* p) { f.vkEnumeratePhysicalDevices(instance, n, p); });

				const detail::adapter_choice pick = detail::pick_adapters(o.adapter_luid, o.choice);
				const uint64_t named = luid_of_adapter(pick.named.Get());
				const uint64_t chosen = luid_of_adapter(pick.chosen.Get());

				auto rank_of = [&](VkPhysicalDevice p)
				{
					VkPhysicalDeviceProperties pp;
					f.vkGetPhysicalDeviceProperties(p, &pp);
					return rank(pp.deviceType, luid_of(p), named, chosen, o.choice);
				};

				std::stable_sort(gpus.begin(), gpus.end(), [&](VkPhysicalDevice a, VkPhysicalDevice b) { return rank_of(a) < rank_of(b); });

				for(VkPhysicalDevice p : gpus)
				{
					VkPhysicalDeviceProperties pp;
					f.vkGetPhysicalDeviceProperties(p, &pp);
					if(pp.apiVersion < o.api_version) continue;

					const auto available = enumerate<VkExtensionProperties>([&](uint32_t* n, VkExtensionProperties* e)
					                                                        { f.vkEnumerateDeviceExtensionProperties(p, nullptr, n, e); });

					extensions = {VK_KHR_SWAPCHAIN_EXTENSION_NAME};
					extensions.insert(extensions.end(), o.required_extensions.begin(), o.required_extensions.end());
					if(!std::all_of(extensions.begin(), extensions.end(), [&](const char* e) { return has(available, e); })) continue;

					for(const char* e : o.optional_extensions)
						if(has(available, e)) extensions.push_back(e);

					if(has(available, VK_EXT_HDR_METADATA_EXTENSION_NAME) &&
					   !std::any_of(extensions.begin(), extensions.end(),
					                [](const char* e) { return std::strcmp(e, VK_EXT_HDR_METADATA_EXTENSION_NAME) == 0; }))
						extensions.push_back(VK_EXT_HDR_METADATA_EXTENSION_NAME);

					const auto families = enumerate<VkQueueFamilyProperties>([&](uint32_t* n, VkQueueFamilyProperties* q)
					                                                         { f.vkGetPhysicalDeviceQueueFamilyProperties(p, n, q); });
					const VkQueueFlags need = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT;

					for(uint32_t i = 0; i < families.size(); i++)
					{
						if((families[i].queueFlags & need) == need && f.vkGetPhysicalDeviceWin32PresentationSupportKHR(p, i))
						{
							physical = p;
							family = i;
							return true;
						}
					}
				}

				return false;
			}

			bool device::impl::make_device(const options& o, const std::vector<const char*>& extensions)
			{
				// every feature the GPU has, unless the program says which
				VkPhysicalDeviceVulkan13Features f13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
				VkPhysicalDeviceVulkan12Features f12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
				VkPhysicalDeviceVulkan11Features f11{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES};
				VkPhysicalDeviceFeatures2 all{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};

				const void* features = o.features;
				if(!features)
				{
					if(o.api_version >= VK_API_VERSION_1_2)
					{
						all.pNext = &f11;
						f11.pNext = &f12;
						if(o.api_version >= VK_API_VERSION_1_3) f12.pNext = &f13;
					}

					f.vkGetPhysicalDeviceFeatures2(physical, &all);

					// bounds checks on every access: slower, and a correct program doesn't need them
					all.features.robustBufferAccess = VK_FALSE;
					f13.robustImageAccess = VK_FALSE;
					features = &all;
				}

				const float priority = 1.0f;
				VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
				qi.queueFamilyIndex = family;
				qi.queueCount = 1;
				qi.pQueuePriorities = &priority;

				VkDeviceCreateInfo ci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
				ci.pNext = features;
				ci.queueCreateInfoCount = 1;
				ci.pQueueCreateInfos = &qi;
				ci.enabledExtensionCount = uint32_t(extensions.size());
				ci.ppEnabledExtensionNames = extensions.data();

				if(f.vkCreateDevice(physical, &ci, nullptr, &dev) != VK_SUCCESS) return false;

				this->extensions.assign(extensions.begin(), extensions.end());
				f.load_device(dev);
				f.vkGetDeviceQueue(dev, family, 0, &queue);
				f.vkGetPhysicalDeviceProperties(physical, &props);
				f.vkGetPhysicalDeviceMemoryProperties(physical, &mem);
				luid = luid_of(physical);

				return true;
			}

			device::device() : m(new impl)
			{
			}

			device::~device() = default;

			std::shared_ptr<device> device::create(const options& o)
			{
				const PFN_vkGetInstanceProcAddr gipa = loader();
				if(!gipa) return nullptr;

				std::shared_ptr<device> d(new device);
				d->m->gipa = gipa;

				std::vector<const char*> extensions;
				if(!d->m->make_instance(o) || !d->m->pick_physical(o, extensions) || !d->m->make_device(o, extensions)) return nullptr;

				return d;
			}

			VkInstance device::instance() const
			{
				return m->instance;
			}

			VkPhysicalDevice device::physical() const
			{
				return m->physical;
			}

			VkDevice device::handle() const
			{
				return m->dev;
			}

			VkQueue device::queue() const
			{
				return m->queue;
			}

			std::mutex& device::queue_lock() const
			{
				return m->queue_lock;
			}

			uint32_t device::queue_family() const
			{
				return m->family;
			}

			PFN_vkGetInstanceProcAddr device::instance_proc() const
			{
				return m->gipa;
			}

			const VkPhysicalDeviceProperties& device::properties() const
			{
				return m->props;
			}

			const VkPhysicalDeviceMemoryProperties& device::memory() const
			{
				return m->mem;
			}

			uint64_t device::adapter_luid() const
			{
				return m->luid;
			}

			bool device::validation() const
			{
				return m->validation;
			}

			uint32_t device::validation_errors() const
			{
				return m->errors;
			}

			bool device::lost() const
			{
				return m->lost;
			}

			void device::mark_lost()
			{
				m->lost = true;
			}

			PFN_vkVoidFunction device::proc(const char* name) const
			{
				if(PFN_vkVoidFunction p = m->f.vkGetDeviceProcAddr(m->dev, name)) return p;
				return m->gipa(m->instance, name);
			}

			bool device::enabled(const char* extension) const
			{
				return std::find(m->extensions.begin(), m->extensions.end(), extension) != m->extensions.end();
			}

			void device::idle()
			{
				std::lock_guard<std::mutex> guard(m->queue_lock);
				if(m->f.vkDeviceWaitIdle(m->dev) == VK_ERROR_DEVICE_LOST) m->lost = true;
			}
		} // namespace vulkan
	} // namespace display
} // namespace yurba
