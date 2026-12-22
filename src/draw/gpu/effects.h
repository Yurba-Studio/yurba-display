#pragma once

#include "backend.h"
#include "../raster.h"

#include <map>
#include <functional>
#include <memory>
#include <unordered_set>
#include <vector>

namespace yurba
{
	namespace display
	{
		namespace draw
		{
			namespace gpu_backend
			{
				// An effect graph node, run on the GPU when drawn.
				class gpu_effect : public effect, public std::enable_shared_from_this<gpu_effect>
				{
					public:
						struct settings
						{
								kind k = kind::opacity;
								float sigma = 3;
								bool hard = false;
								color shadow = {0, 0, 0, 1};
								float matrix[20] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0};
								bool clamp = false;
								float opacity = 1;
								rect crop = rect::infinite();
								draw::matrix affine;
								interpolation filter = interpolation::linear;
								blend_mode blend = blend_mode::multiply;
								composite mode = composite::source_over;
								bool vertical = false;
								int rx = 0;
								int ry = 0;
								bool dilate = false;
								float arithmetic[4] = {0, 0, 0, 0};
								uint8_t tables[4][256];
						};

						// An input as the GPU reads it: a texture with its top left at x, y, or another of these effects. Neither
						// for an image of another kind or an empty recording.
						struct input
						{
								bool set = false;
								texture_ptr texture;
								int x = 0;
								int y = 0;
								int width = 0;
								int height = 0;
								alpha mode = alpha::premultiplied;
								std::shared_ptr<gpu_effect> effect;
						};

						explicit gpu_effect(kind k);

						const settings& get() const { return m_settings; }

						const std::vector<input>& inputs() const { return m_inputs; }

						void set_input(uint32_t index, image* input) override;
						void set_blur(float standard_deviation) override;
						void set_hard_border(bool hard) override;
						void set_shadow_color(const color& c) override;
						void set_shadow_quality(bool quality) override;
						void set_color_matrix(const float (&m)[20], bool clamp_output) override;
						void set_opacity(float opacity) override;
						void set_crop(const rect& r) override;
						void set_affine(const draw::matrix& m, interpolation filter) override;
						void set_blend(blend_mode mode) override;
						void set_composite(composite mode) override;
						void set_vertical(bool vertical) override;
						void set_tables(const float (&tables)[4][256]) override;
						void set_morphology(int rx, int ry, bool dilate) override;
						void set_arithmetic(const float (&k)[4]) override;

					private:
						settings m_settings;
						std::vector<input> m_inputs;
				};

				// Where an image's pixels are: texel (0, 0) of the texture at image pixel x, y, the content within area.
				struct filtered
				{
						texture_ptr texture;
						int x = 0;
						int y = 0;
						raster::area area;
						alpha mode = alpha::premultiplied;
				};

				// Runs effect graphs on the GPU into textures of its own, which stay busy until the batch that draws them is drawn.
				class filter_runner
				{
					public:
						// why the graph can't run on the GPU: an input isn't there or is target, or a step has no pass; null when it can
						const char* refusal(const gpu_effect& e, gpu_texture* target);

						// with the device lock held and no batch pending
						bool run(backend& b, const gpu_effect& e, filtered& out);

						// how an output pixel's centre along an axis maps to the input: at * scale + offset, the kernel stretched
						struct axis_map
						{
								float scale = 1;
								float offset = 0;
								float stretch = 1;
						};

						// in resampled with Catmull-Rom into area, one pass per axis, with the device lock held and no batch pending
						bool resample(backend& b, const filtered& in, const axis_map& x, const axis_map& y, const raster::area& area,
						              filtered& out);

						// image composited onto under in mode, over area
						bool composite(backend& b, const filtered& under, const filtered& image, draw::composite mode,
						               const raster::area& area, filtered& out);

						// what run, resample and composite made has been drawn
						void drawn(backend& b);

						void clear();

					private:
						const char* refused_input(const gpu_effect& e, gpu_texture* target);
						bool on_device(backend& b, const std::function<bool()>& work);
						bool evaluate(const gpu_effect& e, filtered& out);
						bool step(const gpu_effect& e, const filtered& a, filtered& out);
						bool moved(const filtered& a, const gpu_effect::settings& s, filtered& out);
						bool with_second(const gpu_effect& e, const filtered& a, uint32_t kind, uint32_t mode, bool both, filtered& out);
						bool composited(const gpu_effect& e, const filtered& a, filtered& out);
						bool input(const gpu_effect& e, size_t index, filtered& out);
						bool blurred(const filtered& in, const gpu_effect::settings& s, bool shadow, filtered& out);
						bool morphed(const filtered& in, const gpu_effect::settings& s, filtered& out);
						bool pass(filter_pass& p, const filtered& a, const filtered* b, const raster::area& area, filtered& out);
						texture_ptr scratch(int width, int height);

						backend* m_backend = nullptr;
						uint32_t m_draws = 0;
						uint64_t m_generation = 0;
						std::vector<texture_ptr> m_busy;
						// what each effect gave in this run: a graph may read an effect twice
						std::map<const gpu_effect*, filtered> m_done;
						// what refusal() has looked at
						std::unordered_set<const gpu_effect*> m_checked;
				};
			} // namespace gpu_backend
		} // namespace draw
	} // namespace display
} // namespace yurba
