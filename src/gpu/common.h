#pragma once

#include <yurba/display/gpu/device.h>

#include <dxgiformat.h>

#include <string>

namespace yurba
{
	namespace display
	{
		namespace gpu
		{
			DXGI_FORMAT dxgi_format(format f);
			// the levels of a full chain
			uint32_t full_levels(uint32_t width, uint32_t height, uint32_t depth);
			// the bytes that tell pipeline descriptions apart
			std::string pipeline_key(const pipeline_desc& d);
			// whether a pipeline_key is of a pipeline of s
			bool key_has_shader(const std::string& key, const shader* s);
			uint32_t sampler_key(const sampler_desc& d);

			std::unique_ptr<device> create_d3d11(const device_options& o);
			std::unique_ptr<device> adopt_d3d11(std::shared_ptr<d3d11::device> d);
			std::unique_ptr<device> create_d3d12(const device_options& o);
			std::unique_ptr<device> create_vulkan(const device_options& o);
		} // namespace gpu
	} // namespace display
} // namespace yurba
