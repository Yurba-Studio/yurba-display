#pragma once

#include "cpu.h"

#include <span>

// What the effects do to images. An input may be empty and is never changed: an output may share its pixels.
namespace yurba
{
	namespace display
	{
		namespace draw
		{
			namespace cpu
			{
				// soft grows the image by what the blur reaches, otherwise its edge pixels go on and its bounds stay
				raster_image blurred(const raster_image& source, float sigma, bool soft, bool across = true, bool down = true);
				// each channel's largest (dilate) or smallest value within rx, ry pixels
				raster_image morphed(const raster_image& source, int rx, int ry, bool dilate);

				raster_image cropped(const raster_image& source, const rect& r);
				raster_image transformed(const raster_image& source, const matrix& m, interpolation filter);

				// the color where the image is, by its alpha
				raster_image tinted(const raster_image& source, const color& c);
				raster_image faded(const raster_image& source, float opacity);
				raster_image color_matrix(const raster_image& source, const float (&m)[20], bool clamp);
				// 256 values for each of r, g, b and a
				raster_image table_transfer(const raster_image& source, const std::vector<float>& tables);

				raster_image masked(const raster_image& source, const raster_image& mask);
				raster_image arithmetic(const raster_image& d, const raster_image& s, const float (&k)[4]);
				raster_image blended(const raster_image& d, const raster_image& s, blend_mode mode);
				// each input over the ones before it
				raster_image composited(std::span<const raster_image> inputs, composite mode);
			} // namespace cpu
		} // namespace draw
	} // namespace display
} // namespace yurba
