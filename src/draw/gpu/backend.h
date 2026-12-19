#pragma once

#include "texture.h"

#include <yurba/display/draw.h>

#include <d3d11_1.h>

#include <memory>
#include <string>
#include <vector>

namespace yurba
{
	namespace display
	{
		namespace draw
		{
			namespace gpu_backend
			{
				struct instance
				{
						float rect[4];
						float m[4];
						float t[4];
						float s[4];
						float color[4];
						float p0[4];
						float pm[4];
						float pt[4];
						float clip[4];
						float box[4];
						float box_rx[4];
						float box_ry[4];
				};

				constexpr uint32_t k_attributes = sizeof(instance) / 16;
				constexpr uint32_t k_flag_stroke = 1;
				constexpr uint32_t k_paint_linear = 1 << 1;
				constexpr uint32_t k_paint_radial = 2 << 1;
				constexpr uint32_t k_paint_bitmap = 3 << 1;
				constexpr uint32_t k_alpha_ignore = 32;
				constexpr uint32_t k_alpha_straight = 64;
				constexpr uint32_t k_glyph = 128;
				constexpr uint32_t k_glyph_cleartype = 256;
				constexpr uint32_t k_shadow = 512;
				constexpr uint32_t k_shadow_inset = 1024;
				// a path's coverage: device space, alpha from the strip texture, or whole with k_path_span
				constexpr uint32_t k_path = 2048;
				constexpr uint32_t k_path_span = 4096;
				// a glyph's coverage from the strip texture, three bytes a pixel with ClearType
				constexpr uint32_t k_glyph_strip = 8192;
				// with k_paint_bitmap: a pattern, extended in x by the bits from 3 on and in y by those from k_extend_y_shift on
				constexpr uint32_t k_paint_pattern = 16384;
				constexpr uint32_t k_extend_y_shift = 15;
				// a path covers every pixel it touches in whole
				constexpr uint32_t k_path_whole = 1 << 17;
				constexpr uint32_t k_strip_width = 2048;
				constexpr uint32_t k_strip_height = 512;
				// larger text is filled from its outline
				constexpr float k_max_glyph_em = 160;
				// a cubic image made smaller than this many times goes to Direct2D: the kernel would read too many texels
				constexpr float k_max_stretch = 64;
				// gradient stops, a colour and an offset each, k_row_stops to a row; a gradient takes as many rows as it needs
				constexpr uint32_t k_ramp_rows = 64;
				constexpr uint32_t k_row_stops = 64;
				constexpr uint32_t k_max_stops = k_row_stops * 16;
				constexpr uint32_t k_ramp_width = k_row_stops * 2;
				constexpr size_t k_batch_limit = 4096;
				constexpr float k_far = 1e9f;
				// Direct3D 12 and Vulkan: frames the CPU may queue ahead, and the draws one has room for
				constexpr uint32_t k_frames = 4;
				constexpr uint32_t k_frame_draws = 2048;

				class glyph_atlas;

				// The constants of a pass of filter.hlsl.
				struct filter_pass
				{
						float out_rect[4];
						float out_size[2];
						float out_origin[2];
						float a_area[4];
						float a_map[4];
						float b_area[4];
						float b_map[4];
						float params[4];
						float tint[4];
						float rows[5][4];
						uint32_t mode[4];
						// table transfer: 256 bytes for each of r, g, b, a
						uint8_t tables[4][256];
				};

				// The display::gpu device of one generation of the shared device, and what every context draws with.
				// Used only while the drawing device's lock is held.
				struct backend : std::enable_shared_from_this<backend>
				{
						uint64_t generation = 0;
						// Direct3D 11 only
						ComPtr<ID3D11DeviceContext1> context;
						ComPtr<ID3DDeviceContextState> state;
						std::unique_ptr<dg::device> dev;
						std::unique_ptr<dg::shader> program;
						const dg::pipeline* over = nullptr;
						const dg::pipeline* copy = nullptr;
						const dg::pipeline* add = nullptr;
						const dg::pipeline* min = nullptr;
						const dg::pipeline* max = nullptr;
						const dg::pipeline* mask = nullptr;
						std::unique_ptr<dg::shader> plain_program;
						const dg::pipeline* plain_over = nullptr;
						const dg::pipeline* plain_copy = nullptr;
						const dg::sampler* linear = nullptr;
						const dg::sampler* nearest = nullptr;
						std::unique_ptr<dg::shader> filter_program;
						const dg::pipeline* filter = nullptr;
						std::unique_ptr<dg::buffer> instances;
						uint64_t instances_size = 0;
						// the batch being drawn, as it goes to the GPU
						std::vector<instance> planned;
						// the strips of the batch being drawn
						std::unique_ptr<dg::texture> strips;
						// every context's glyphs
						std::shared_ptr<glyph_atlas> atlas;

						std::vector<std::shared_ptr<d3d11_bridge>> bridges;
						// the external textures in use in this scope
						std::vector<gpu_texture*> held;

						// api on the GPU of d3d, or d3d itself
						bool make(uint64_t gen, dg::api api, ID3D11Device* d3d);
						// on a program's device
						bool make(uint64_t gen, std::unique_ptr<dg::device> hosted);
						bool make_quads();
						bool make_filter();
						bool make_plain();

						// Drawing between the two: on Direct3D 11 with a context state of its own, so Direct2D's stays as it left it.
						class scope
						{
							public:
								explicit scope(backend& b);
								~scope();
								scope(const scope&) = delete;
								scope& operator=(const scope&) = delete;

							private:
								backend& m_backend;
								ComPtr<ID3DDeviceContextState> m_before;
						};

						// null when the device can't make it; with neither pixels nor zeroed the content is whatever was there
						texture_ptr create(uint32_t width, uint32_t height, bool target, const void* pixels, uint32_t pitch, bool zeroed);
						// a Direct3D 11 texture, which stays the caller's
						texture_ptr adopt(ID3D11Texture2D* t, bool overwritten = false);

						// A target of this size used earlier, or a new one: what it holds is left from before. Given back with
						// keep() once everything that reads it is recorded.
						texture_ptr take(uint32_t width, uint32_t height);
						void keep(texture_ptr t);

						void drop_spare() { m_spare.clear(); }

						// t to draw with in a scope, with what Direct3D 11 put there; written: it is the target
						dg::texture* use(gpu_texture* t, bool written = false);
						// external textures back to Direct3D 11
						void give_back();

						// counts recorded work and sends it when there is enough; nothing on Direct3D 11
						void worked(uint32_t draws, uint64_t bytes);
						void submit();
						// sends everything, t's new picture for the program's device with it
						void publish(dg::texture& t);
						void trim();

						// by gpu_context::blending: over, copy, add, min, max, mask, plain_over, plain_copy
						const dg::pipeline* pipeline(uint32_t blending) const
						{
							const dg::pipeline* all[] = {over, copy, add, min, max, mask, plain_over, plain_copy};
							return blending < 8 ? all[blending] : over;
						}

					private:
						struct spare
						{
								texture_ptr texture;
								uint64_t since = 0;
						};

						uint32_t m_draws = 0;
						uint64_t m_bytes = 0;
						std::vector<spare> m_spare;

						void sent();
						texture_ptr own(std::unique_ptr<dg::texture> t);
						std::shared_ptr<d3d11_bridge> bridge_to(ID3D11Device* d3d);
				};

				// The backend of a generation, Direct3D 11's where api can't run on the GPU; null when none can.
				std::shared_ptr<backend> current(dg::api api, uint64_t generation);

				// The program's device that a generation draws on.
				struct host
				{
						uint64_t generation = 0; // 0: none
						dg::api api = dg::api::d3d11;
						uint64_t luid = 0;
						bool warp = false;
						std::unique_ptr<dg::device> dev; // until the backend takes it
				};

				// generation 0: the generation draws on the process's own device (dev stays inside)
				host host_of(uint64_t generation);

				void premultiplied(const color& c, float opacity, float out[4]);
				std::string stops_key(const std::vector<gradient_stop>& stops);
				texture_ptr texture_of(image& i);
			} // namespace gpu_backend
		} // namespace draw
	} // namespace display
} // namespace yurba
