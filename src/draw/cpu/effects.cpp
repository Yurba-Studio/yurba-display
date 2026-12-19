#include "filters.h"

#include <algorithm>
#include <unordered_map>

namespace yurba
{
	namespace display
	{
		namespace draw
		{
			namespace cpu
			{
				namespace
				{
					// Results of one evaluation: an effect used twice in a graph is worked out once.
					class evaluation
					{
						public:
							evaluation() { ++s_depth; }

							~evaluation()
							{
								if(--s_depth == 0) s_results.clear();
							}

							evaluation(const evaluation&) = delete;
							evaluation& operator=(const evaluation&) = delete;

							raster_image result_of(const image& i, source_image& source)
							{
								if(const auto known = s_results.find(&i); known != s_results.end()) return known->second;

								raster_image result = source.evaluate();
								s_results.emplace(&i, result);
								return result;
							}

						private:
							static thread_local std::unordered_map<const image*, raster_image> s_results;
							static thread_local int s_depth;
					};

					thread_local std::unordered_map<const image*, raster_image> evaluation::s_results;
					thread_local int evaluation::s_depth = 0;

					class cpu_effect : public effect, public source_image, public std::enable_shared_from_this<cpu_effect>
					{
						public:
							explicit cpu_effect(kind k) : m_kind(k) {}

							void set_input(uint32_t index, image* input) override
							{
								if(m_inputs.size() <= index) m_inputs.resize(index + 1);

								m_inputs[index] = {input, keep(input)};
							}

							void set_blur(float standard_deviation) override { m_sigma = standard_deviation; }

							void set_hard_border(bool hard) override { m_hard = hard; }

							void set_shadow_color(const color& c) override { m_color = c; }

							void set_shadow_quality(bool) override {}

							void set_color_matrix(const float (&m)[20], bool clamp_output) override
							{
								std::copy(m, m + 20, m_matrix);
								m_clamp = clamp_output;
							}

							void set_opacity(float opacity) override { m_opacity = opacity; }

							void set_crop(const rect& r) override { m_crop = r; }

							void set_affine(const matrix& m, interpolation filter) override
							{
								m_affine = m;
								m_filter = filter;
							}

							void set_blend(blend_mode mode) override { m_blend = mode; }

							void set_composite(composite mode) override { m_composite = mode; }

							void set_vertical(bool vertical) override { m_vertical = vertical; }

							void set_tables(const float (&tables)[4][256]) override
							{
								m_tables.assign(&tables[0][0], &tables[0][0] + 4 * 256);
							}

							void set_morphology(int rx, int ry, bool dilate) override
							{
								m_rx = rx;
								m_ry = ry;
								m_dilate = dilate;
							}

							void set_arithmetic(const float (&k)[4]) override { std::copy(k, k + 4, m_arithmetic); }

							raster_image evaluate() override;

						private:
							raster_image input(size_t i)
							{
								if(i >= m_inputs.size() || !m_inputs[i].raw) return {};

								return cpu::evaluate(*m_inputs[i].raw);
							}

							struct slot
							{
									image* raw = nullptr;
									std::shared_ptr<image> owned;
							};

							kind m_kind;
							std::vector<slot> m_inputs;
							float m_sigma = 3;
							bool m_hard = false;
							color m_color = {0, 0, 0, 1};
							float m_matrix[20] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
							bool m_clamp = false;
							float m_opacity = 1;
							rect m_crop = rect::infinite();
							matrix m_affine;
							interpolation m_filter = interpolation::linear;
							blend_mode m_blend = blend_mode::multiply;
							composite m_composite = composite::source_over;
							bool m_vertical = false;
							// 256 values of each channel
							std::vector<float> m_tables;
							int m_rx = 0;
							int m_ry = 0;
							bool m_dilate = false;
							float m_arithmetic[4] = {0, 0, 0, 0};
					};

					raster_image cpu_effect::evaluate()
					{
						switch(m_kind)
						{
						case kind::gaussian_blur:
							return blurred(input(0), m_sigma, !m_hard);
						case kind::shadow:
							return tinted(blurred(input(0), m_sigma, true), m_color);
						case kind::directional_blur:
							return blurred(input(0), m_sigma, !m_hard, !m_vertical, m_vertical);
						case kind::table_transfer:
							return table_transfer(input(0), m_tables);
						case kind::morphology:
							return morphed(input(0), m_rx, m_ry, m_dilate);
						case kind::color_matrix:
							return color_matrix(input(0), m_matrix, m_clamp);
						case kind::opacity:
							return faded(input(0), m_opacity);
						case kind::crop:
							return cropped(input(0), m_crop);
						case kind::affine:
							return transformed(input(0), m_affine, m_filter);
						case kind::alpha_mask:
							return masked(input(0), input(1));
						// input 0 is the destination, input 1 the source
						case kind::arithmetic:
							return arithmetic(input(0), input(1), m_arithmetic);
						case kind::blend:
							return blended(input(0), input(1), m_blend);
						case kind::composite:
						{
							std::vector<raster_image> inputs;
							for(size_t i = 0; i < m_inputs.size(); ++i)
								inputs.push_back(input(i));

							return composited(inputs, m_composite);
						}
						}

						return {};
					}

					class recorded_image : public image, public source_image, public std::enable_shared_from_this<recorded_image>
					{
						public:
							explicit recorded_image(raster_image r) : m_raster(std::move(r)) {}

							raster_image evaluate() override { return m_raster; }

						private:
							raster_image m_raster;
					};
				} // namespace

				raster_image evaluate(image& i)
				{
					if(auto* px = dynamic_cast<pixmap*>(&i))
					{
						pixmap_ptr own = px->weak_from_this().lock();
						if(!own) own = std::make_shared<pixmap>(*px);

						return {own, 0, 0};
					}

					auto* source = dynamic_cast<source_image*>(&i);
					return source ? evaluation().result_of(i, *source) : raster_image{};
				}

				std::shared_ptr<image> keep(image* i)
				{
					if(auto* px = dynamic_cast<pixmap*>(i)) return px->weak_from_this().lock();
					if(auto* e = dynamic_cast<cpu_effect*>(i)) return std::static_pointer_cast<effect>(e->weak_from_this().lock());
					if(auto* r = dynamic_cast<recorded_image*>(i)) return std::static_pointer_cast<image>(r->weak_from_this().lock());

					return nullptr;
				}

				effect_ptr create_effect(effect::kind k)
				{
					return std::make_shared<cpu_effect>(k);
				}

				std::shared_ptr<image> recorded(raster_image r)
				{
					return std::make_shared<recorded_image>(std::move(r));
				}
			} // namespace cpu
		} // namespace draw
	} // namespace display
} // namespace yurba
