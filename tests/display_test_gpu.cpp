// Called from display_test.cpp.
#include <yurba/display/window.h>
#include <yurba/display/d3d12.h>
#include <yurba/display/vulkan.h>
#include <wrl/client.h>
#include <cstdio>
#include <cstring>

using namespace yurba::display;
using Microsoft::WRL::ComPtr;

// display_test.cpp's
void gpu_check(bool ok, const char* what);
void gpu_pump();
#define check         gpu_check
#define pump_messages gpu_pump

namespace
{
	// one command list on the device's queue: record, run, wait
	struct d3d12_commands
	{
			d3d12::device& dev;
			ComPtr<ID3D12CommandAllocator> alloc;
			ComPtr<ID3D12GraphicsCommandList> list;

			explicit d3d12_commands(d3d12::device& d) : dev(d)
			{
				dev.d3d()->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&alloc));

				if(alloc) dev.d3d()->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc.Get(), nullptr, IID_PPV_ARGS(&list));
			}

			bool ok() const { return list != nullptr; }

			void barrier(ID3D12Resource* r, D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to)
			{
				D3D12_RESOURCE_BARRIER b{};
				b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
				b.Transition.pResource = r;
				b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
				b.Transition.StateBefore = from;
				b.Transition.StateAfter = to;

				list->ResourceBarrier(1, &b);
			}

			void run()
			{
				list->Close();

				ID3D12CommandList* lists[] = {list.Get()};
				dev.queue()->ExecuteCommandLists(1, lists);

				dev.idle();

				alloc->Reset();
				list->Reset(alloc.Get(), nullptr);
			}
	};

	// clears the surface's back buffer, reads its top-left pixel back (BGRA) and leaves the buffer ready to present
	uint32_t d3d12_clear_and_read(d3d12::surface& s, const float rgba[4])
	{
		auto& dev = *s.owner();
		d3d12_commands c(dev);
		ID3D12Resource* back = s.back_buffer();
		if(!c.ok() || !back) return 0;

		D3D12_HEAP_PROPERTIES heap{D3D12_HEAP_TYPE_READBACK};
		D3D12_RESOURCE_DESC rd{};
		rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
		rd.Width = 256;
		rd.Height = 1;
		rd.DepthOrArraySize = 1;
		rd.MipLevels = 1;
		rd.SampleDesc.Count = 1;
		rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

		ComPtr<ID3D12Resource> readback;
		if(FAILED(dev.d3d()->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
		                                             IID_PPV_ARGS(&readback))))
			return 0;

		c.barrier(back, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET);
		c.list->ClearRenderTargetView(s.rtv(), rgba, 0, nullptr);
		c.barrier(back, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE);

		D3D12_TEXTURE_COPY_LOCATION dst{readback.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT};
		dst.PlacedFootprint.Footprint = {DXGI_FORMAT_B8G8R8A8_UNORM, 1, 1, 1, 256};

		D3D12_TEXTURE_COPY_LOCATION src{back, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
		src.SubresourceIndex = 0;

		D3D12_BOX box{0, 0, 0, 1, 1, 1};

		c.list->CopyTextureRegion(&dst, 0, 0, 0, &src, &box);
		c.barrier(back, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_PRESENT);

		c.run();

		void* range = nullptr;
		D3D12_RANGE read{0, 4};
		if(FAILED(readback->Map(0, &read, &range))) return 0;

		uint32_t px;
		std::memcpy(&px, range, 4);
		readback->Unmap(0, nullptr);

		return px;
	}

	void test_d3d12_surface(const std::shared_ptr<d3d12::device>& dev, bool composition)
	{
		window_options o;
		o.width = 320;
		o.height = 200;
		o.title = L"YurbaDisplay D3D12";

		auto w = window::create(o, nullptr);
		if(!w) return check(false, "d3d12: window");

		d3d12::surface_options so;
		so.composition = composition;

		auto s = d3d12::surface::create(dev, w->hwnd(), w->width(), w->height(), so);
		check(s != nullptr, composition ? "d3d12 surface (composition)" : "d3d12 surface (hwnd)");
		if(!s) return;

		check(s->width() == w->width() && s->height() == w->height() && s->buffer_count() == 3, "d3d12 surface size and buffers");
		check(!composition || !s->tearing(), "d3d12: no tearing for a composition swap chain");

		const float green[4] = {0, 1, 0, 1};
		check(d3d12_clear_and_read(*s, green) == 0xFF00FF00, "d3d12: cleared back buffer reads green");

		const UINT first = s->index();
		check(s->present(1) == present_result::ok, "d3d12 present");
		check(s->index() != first, "d3d12: the next buffer after present");

		check(s->resize(400, 300) && s->width() == 400 && s->height() == 300, "d3d12 resize");

		D3D12_RESOURCE_DESC bd = s->back_buffer()->GetDesc();
		check(bd.Width == 400 && bd.Height == 300, "d3d12: buffers of the new size");

		const float blue[4] = {0, 0, 1, 1};
		check(d3d12_clear_and_read(*s, blue) == 0xFF0000FF, "d3d12: cleared after resize reads blue");
		check(s->present(0) == present_result::ok, "d3d12 present without vsync");

		check(s->set_color(color_mode::scrgb) && s->format() == DXGI_FORMAT_R16G16B16A16_FLOAT, "d3d12: scRGB");

		bd = s->back_buffer()->GetDesc();
		check(bd.Format == DXGI_FORMAT_R16G16B16A16_FLOAT && bd.Width == 400 && s->present(1) == present_result::ok,
		      "d3d12: scRGB buffers and present");
		check(s->set_hdr_metadata(hdr_metadata()), "d3d12: HDR metadata");

		check(s->set_color(color_mode::sdr10) && s->back_buffer()->GetDesc().Format == DXGI_FORMAT_R10G10B10A2_UNORM, "d3d12: 10-bit SDR");
		check(s->set_color(color_mode::sdr) && d3d12_clear_and_read(*s, green) == 0xFF00FF00, "d3d12: back to SDR");
	}

	void test_d3d12()
	{
		auto dev = d3d12::device::create();
		check(dev != nullptr, "d3d12::device::create");
		if(!dev) return;

		check(dev->d3d() && dev->queue() && dev->factory() && dev->fence(), "d3d12 device parts");
		check(dev->warp() || dev->adapter_luid() == display_adapter_luid(), "d3d12 device on the display's GPU");

		const uint64_t v = dev->signal();
		check(dev->wait(v, 5000) && dev->completed() >= v, "d3d12 fence signal and wait");

		dev->idle();

		check(!dev->removed(), "d3d12 not removed");
		check(dev->composition() != nullptr, "d3d12 composition device");

		d3d12::device::options same;
		same.adapter_luid = dev->adapter_luid();
		same.choice = gpu_preference::low_power;

		auto again = d3d12::device::create(same);
		check(again && again->adapter_luid() == dev->adapter_luid(), "d3d12 device by LUID");

		d3d12::device::options warp;
		warp.force_warp = true;

		auto soft = d3d12::device::create(warp);
		check(soft && soft->warp(), "d3d12 WARP device");

		test_d3d12_surface(dev, true);
		test_d3d12_surface(dev, false);
		if(soft) test_d3d12_surface(soft, false);

		check(d3d12::surface::create(dev, nullptr, 10, 10) == nullptr, "d3d12: no window, no handle");
		pump_messages();
	}

	struct vk_fns
	{
#define T(name) PFN_##name name = nullptr;
#define VK_TEST_FNS(X)                                                                                                                     \
	X(vkCreateCommandPool)                                                                                                                 \
	X(vkDestroyCommandPool)                                                                                                                \
	X(vkAllocateCommandBuffers)                                                                                                            \
	X(vkBeginCommandBuffer)                                                                                                                \
	X(vkEndCommandBuffer)                                                                                                                  \
	X(vkCmdPipelineBarrier)                                                                                                                \
	X(vkCmdClearColorImage)                                                                                                                \
	X(vkCmdCopyImageToBuffer)                                                                                                              \
	X(vkQueueSubmit)                                                                                                                       \
	X(vkCreateFence)                                                                                                                       \
	X(vkDestroyFence)                                                                                                                      \
	X(vkWaitForFences)                                                                                                                     \
	X(vkResetFences)                                                                                                                       \
	X(vkResetCommandBuffer)                                                                                                                \
	X(vkCreateBuffer)                                                                                                                      \
	X(vkDestroyBuffer)                                                                                                                     \
	X(vkGetBufferMemoryRequirements)                                                                                                       \
	X(vkAllocateMemory)                                                                                                                    \
	X(vkFreeMemory)                                                                                                                        \
	X(vkBindBufferMemory)                                                                                                                  \
	X(vkMapMemory)                                                                                                                         \
	X(vkUnmapMemory)
			VK_TEST_FNS(T)
#undef T

			explicit vk_fns(const vulkan::device& d)
			{
#define T(name) name = d.proc<PFN_##name>(#name);
				VK_TEST_FNS(T)
#undef T
			}
	};

	// a host-visible buffer the size of one pixel row, for reading an image back
	struct vk_readback
	{
			const vulkan::device& dev;
			const vk_fns& f;
			VkBuffer buffer = VK_NULL_HANDLE;
			VkDeviceMemory memory = VK_NULL_HANDLE;

			vk_readback(const vulkan::device& d, const vk_fns& fns) : dev(d), f(fns)
			{
				VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
				bi.size = 256;
				bi.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;

				if(f.vkCreateBuffer(dev.handle(), &bi, nullptr, &buffer) != VK_SUCCESS) return;

				VkMemoryRequirements req;
				f.vkGetBufferMemoryRequirements(dev.handle(), buffer, &req);

				const auto& mem = dev.memory();
				for(uint32_t i = 0; i < mem.memoryTypeCount; i++)
				{
					const VkMemoryPropertyFlags want = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
					if(!(req.memoryTypeBits & (1u << i)) || (mem.memoryTypes[i].propertyFlags & want) != want) continue;

					VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
					ai.allocationSize = req.size;
					ai.memoryTypeIndex = i;

					if(f.vkAllocateMemory(dev.handle(), &ai, nullptr, &memory) == VK_SUCCESS) break;
				}

				if(memory) f.vkBindBufferMemory(dev.handle(), buffer, memory, 0);
			}

			~vk_readback()
			{
				if(buffer) f.vkDestroyBuffer(dev.handle(), buffer, nullptr);
				if(memory) f.vkFreeMemory(dev.handle(), memory, nullptr);
			}

			uint32_t pixel() const
			{
				void* p = nullptr;
				if(f.vkMapMemory(dev.handle(), memory, 0, 4, 0, &p) != VK_SUCCESS) return 0;

				uint32_t px;
				std::memcpy(&px, p, 4);
				f.vkUnmapMemory(dev.handle(), memory);

				return px;
			}
	};

	void image_barrier(const vk_fns& f, VkCommandBuffer cb, VkImage image, VkImageLayout from, VkImageLayout to)
	{
		VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
		b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT;
		b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT;
		b.oldLayout = from;
		b.newLayout = to;
		b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		b.image = image;
		b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};

		f.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1,
		                       &b);
	}

	// acquires an image, clears it, reads its top-left pixel back and presents it; 0 if any step failed
	uint32_t vk_frame(vulkan::surface& s, const vk_fns& f, VkCommandBuffer cb, VkFence fence, const VkClearColorValue& colour,
	                  vulkan::frame_result* presented = nullptr)
	{
		auto& dev = *s.owner();
		vulkan::frame fr;
		if(s.acquire(fr) != vulkan::frame_result::ok) return 0;

		vk_readback rb(dev, f);

		f.vkResetCommandBuffer(cb, 0);

		VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
		bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;

		f.vkBeginCommandBuffer(cb, &bi);

		image_barrier(f, cb, fr.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);

		const VkImageSubresourceRange all = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
		f.vkCmdClearColorImage(cb, fr.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &colour, 1, &all);

		image_barrier(f, cb, fr.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);

		VkBufferImageCopy copy{};
		copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
		copy.imageExtent = {1, 1, 1};

		f.vkCmdCopyImageToBuffer(cb, fr.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, rb.buffer, 1, &copy);
		image_barrier(f, cb, fr.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);

		f.vkEndCommandBuffer(cb);

		const VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
		VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
		si.waitSemaphoreCount = 1;
		si.pWaitSemaphores = &fr.acquired;
		si.pWaitDstStageMask = &wait_stage;
		si.commandBufferCount = 1;
		si.pCommandBuffers = &cb;
		si.signalSemaphoreCount = 1;
		si.pSignalSemaphores = &fr.ready;

		f.vkResetFences(dev.handle(), 1, &fence);
		if(f.vkQueueSubmit(dev.queue(), 1, &si, fence) != VK_SUCCESS) return 0;

		f.vkWaitForFences(dev.handle(), 1, &fence, VK_TRUE, 5'000'000'000ull);

		const vulkan::frame_result r = s.present();
		if(presented) *presented = r;

		return rb.pixel();
	}

	void test_vulkan()
	{
		auto dev = vulkan::device::create();
		if(!dev)
		{
			std::printf("(no Vulkan driver: the Vulkan checks are skipped)\n");
			return;
		}

		check(dev->instance() && dev->physical() && dev->handle() && dev->queue(), "vulkan device parts");
		check(dev->adapter_luid() == display_adapter_luid(), "vulkan device on the display's GPU");
		check(dev->properties().apiVersion >= VK_API_VERSION_1_3, "vulkan 1.3");
		check(dev->enabled(VK_KHR_SWAPCHAIN_EXTENSION_NAME) && !dev->enabled("VK_KHR_nothing"), "vulkan enabled()");
		check(dev->proc("vkCmdDraw") != nullptr && dev->proc("vkNoSuchFunction") == nullptr, "vulkan proc()");

		vulkan::device::options by_luid;
		by_luid.adapter_luid = dev->adapter_luid();
		by_luid.choice = gpu_preference::low_power;

		auto again = vulkan::device::create(by_luid);
		check(again && again->adapter_luid() == dev->adapter_luid(), "vulkan device by LUID");

		vulkan::device::options fast;
		fast.choice = gpu_preference::high_performance;

		auto big = vulkan::device::create(fast);
		check(big && big->properties().deviceType != VK_PHYSICAL_DEVICE_TYPE_CPU, "vulkan high-performance device");

		vulkan::device::options impossible;
		impossible.required_extensions = {"VK_KHR_nothing"};

		check(vulkan::device::create(impossible) == nullptr, "vulkan: no GPU without a required extension");

		vulkan::device::options optional;
		optional.optional_extensions = {VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME, "VK_KHR_nothing"};

		auto opt = vulkan::device::create(optional);
		check(opt && !opt->enabled("VK_KHR_nothing"), "vulkan optional extensions");

		window_options o;
		o.width = 320;
		o.height = 200;
		o.title = L"YurbaDisplay Vulkan";

		auto w = window::create(o, nullptr);
		if(!w) return check(false, "vulkan: window");

		auto s = vulkan::surface::create(dev, w->hwnd(), w->width(), w->height());
		check(s != nullptr, "vulkan surface");
		if(!s) return;

		check(s->width() == w->width() && s->height() == w->height(), "vulkan surface size");
		check(s->image_count() >= 2 && s->image(0) && s->view(0) && s->generation() == 1, "vulkan images");
		check(s->format() == VK_FORMAT_B8G8R8A8_UNORM, "vulkan B8G8R8A8 images");

		vk_fns f(*dev);

		VkCommandPoolCreateInfo pi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
		pi.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
		pi.queueFamilyIndex = dev->queue_family();

		VkCommandPool pool = VK_NULL_HANDLE;
		f.vkCreateCommandPool(dev->handle(), &pi, nullptr, &pool);

		VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
		ai.commandPool = pool;
		ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
		ai.commandBufferCount = 1;

		VkCommandBuffer cb = VK_NULL_HANDLE;
		f.vkAllocateCommandBuffers(dev->handle(), &ai, &cb);

		VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
		VkFence fence = VK_NULL_HANDLE;
		f.vkCreateFence(dev->handle(), &fi, nullptr, &fence);

		vulkan::frame_result presented = vulkan::frame_result::failed;
		const VkClearColorValue green = {{0, 1, 0, 1}};

		check(vk_frame(*s, f, cb, fence, green, &presented) == 0xFF00FF00, "vulkan: cleared image reads green");
		check(presented == vulkan::frame_result::ok, "vulkan present");

		for(int i = 0; i < 5; i++)
			vk_frame(*s, f, cb, fence, green); // every image once, the semaphores reused

		// the window's new size: the swap chain is made again at the next acquire
		SetWindowPos(w->hwnd(), nullptr, 0, 0, 500, 300, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
		pump_messages();

		s->resize(w->width(), w->height());

		const VkClearColorValue blue = {{0, 0, 1, 1}};
		check(vk_frame(*s, f, cb, fence, blue) == 0xFF0000FF, "vulkan: cleared after resize reads blue");
		check(s->generation() == 2 && s->width() == w->width() && s->height() == w->height(), "vulkan resize");

		s->set_vsync(false);
		check(vk_frame(*s, f, cb, fence, green) == 0xFF00FF00 && s->generation() == 3, "vulkan without vsync");

		s->set_vsync(false);
		vk_frame(*s, f, cb, fence, green);
		check(s->generation() == 3, "vulkan: the same mode makes nothing again");

		// colour modes the surface offers: images of the new format at the next acquire
		struct mode
		{
				color_mode c;
				VkColorSpaceKHR space;
				uint32_t green; // the first four bytes of a green pixel
				const char* name;
		};

		const mode modes[] = {{color_mode::scrgb, VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT, 0x3C000000, "scRGB"},
		                      {color_mode::sdr10, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR, 0xC00FFC00, "10-bit SDR"}};

		for(const mode& m : modes)
		{
			if(!s->set_color(m.c))
			{
				std::printf("vulkan: %s not offered\n", m.name);
				continue;
			}

			check(s->color() != m.c, "vulkan: colour changes at the next acquire");

			const uint32_t px = vk_frame(*s, f, cb, fence, green);
			check(px == m.green && s->color() == m.c && s->color_space() == m.space, "vulkan colour mode");
		}

		check(s->set_color(color_mode::sdr) && vk_frame(*s, f, cb, fence, green) == 0xFF00FF00 && s->format() == VK_FORMAT_B8G8R8A8_UNORM,
		      "vulkan: back to SDR");

		check(s->set_hdr_metadata(hdr_metadata()) == dev->enabled(VK_EXT_HDR_METADATA_EXTENSION_NAME), "vulkan HDR metadata");

		// minimized: nothing to draw into
		ShowWindow(w->hwnd(), SW_SHOWMINNOACTIVE);
		pump_messages();

		vulkan::frame fr;
		const vulkan::frame_result r = s->acquire(fr, 0);
		check(r == vulkan::frame_result::skip || r == vulkan::frame_result::ok, "vulkan: minimized acquire skips or goes on");

		ShowWindow(w->hwnd(), SW_HIDE);

		dev->idle();
		f.vkDestroyFence(dev->handle(), fence, nullptr);
		f.vkDestroyCommandPool(dev->handle(), pool, nullptr);

		check(!dev->lost(), "vulkan not lost");
		check(dev->validation_errors() == 0, "vulkan: no validation errors");

		pump_messages();
	}
} // namespace

void test_gpu_backends()
{
	test_d3d12();
	test_vulkan();
}
