#pragma once

#include "raster.h"

#include <yurba/display/draw.h>

#include <dwrite_3.h>

#include <cstdint>
#include <functional>
#include <vector>

namespace yurba
{
	namespace display
	{
		namespace draw
		{
			// glyph coverage of a run, its top left at x, y; three values a pixel for ClearType
			struct glyph_mask
			{
					int x = 0;
					int y = 0;
					int width = 0;
					int height = 0;
					bool cleartype = false;
					std::vector<uint8_t> alpha;
			};

			// The coverage DirectWrite gives in the rendering mode Direct2D picks for the face, size and transform. Only what is
			// inside clip, if given: a long turned run's whole box can take gigabytes.
			bool glyph_coverage(const glyph_run& run, point origin, const matrix& m, text_antialias mode, glyph_mask& out,
			                    const raster::area* clip = nullptr);

			// The places in a pixel that Direct2D puts an upright glyph at.
			struct glyph_grid
			{
					int x = 1;
					int y = 1;
			};

			glyph_grid glyph_grid_of(text_antialias mode, IDWriteFontFace* face, float em, float sx, float sy);

			// phases count in these, a multiple of every grid
			constexpr int k_phase_units = 120;

			// A glyph's whole pixel and its place in it.
			struct glyph_spot
			{
					int x = 0;
					int y = 0;
					uint8_t phase_x = 0;
					uint8_t phase_y = 0;
			};

			glyph_spot spot_of(const glyph_grid& grid, point at);

			// calls layer for each colour layer of the run, with its colour or null for the text's own; false when the run has none
			bool color_layers(const glyph_run& run, point origin, const std::function<void(const glyph_run&, point, const color*)>& layer);

			// calls glyphs for each glyph run of the layout, and fill for underlines and strikethroughs
			void layout_runs(IDWriteTextLayout* layout, point origin, const std::function<void(const glyph_run&, point)>& glyphs,
			                 const std::function<void(const rect&)>& fill);
		} // namespace draw
	} // namespace display
} // namespace yurba
