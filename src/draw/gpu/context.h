#pragma once

#include "atlas.h"
#include "backend.h"
#include "bitmap.h"
#include "effects.h"
#include "../raster.h"

#include <map>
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
				class gpu_context : public context, public pending
				{
					public:
						// origin: the target pixel (0, 0) stands for this point of the device
						explicit gpu_context(dg::api api, point origin = {});

						~gpu_context() override;

						void begin_draw() override { m_drawing = true; }

						// the target isn't held between draws
						bool end_draw() override;

						void set_target(image* target) override
						{
							flush_gpu();
							m_target = target ? texture_of(*target) : nullptr;
						}

						void flush() override { flush_gpu(); }

						void draw_pending() override { flush_gpu(); }

						uint64_t generation() const override { return m_generation; }

						void set_transform(const matrix& m) override
						{
							m_user = m;
							m_transform = m * matrix::translation(-m_origin.x, -m_origin.y);
						}

						matrix transform() const override { return m_user; }

						void set_primitive_blend(primitive_blend b) override
						{
							// the blend is the batch's
							if(b != m_blend) flush_gpu();

							m_blend = b;
						}

						void set_text_antialias(text_antialias mode) override { m_text_antialias = mode; }

						void clear(const color& c) override;

						void fill_rect(const rect& r, const paint& p) override
						{
							if(!usable() || !paint_ok(p) || !shape(r, 0, 0, 0, p)) refused("fill_rect");
						}

						void stroke_rect(const rect& r, const paint& p, float width, const stroke* style) override
						{
							if(!usable() || !paint_ok(p) ||
							   !(stroke_ok(style) ? shape(r, 0, 0, width, p) : path_cover(path::from_rect(r), p, width, style)))
								refused("stroke_rect");
						}

						void fill_path(const path& s, const paint& p) override
						{
							if(!usable() || !paint_ok(p) || !path_cover(s, p, 0, nullptr)) refused("fill_path");
						}

						void stroke_path(const path& s, const paint& p, float width, const stroke* style) override
						{
							if(!usable() || !paint_ok(p) || !path_cover(s, p, width, style)) refused("stroke_path");
						}

						void fill_rounded_rect(const rect& r, float rx, float ry, const paint& p) override
						{
							if(!usable() || !paint_ok(p) || !shape(r, rx, ry, 0, p)) refused("fill_rounded_rect");
						}

						void stroke_rounded_rect(const rect& r, float rx, float ry, const paint& p, float width,
						                         const stroke* style) override;

						void draw_line(point from, point to, const paint& p, float width, const stroke* style) override;

						void fill_ellipse(point center, float rx, float ry, const paint& p) override
						{
							const rect r = {center.x - rx, center.y - ry, center.x + rx, center.y + ry};
							if(!usable() || !paint_ok(p) || !shape(r, rx, ry, 0, p)) refused("fill_ellipse");
						}

						void stroke_ellipse(point center, float rx, float ry, const paint& p, float width, const stroke* style) override;

						void draw_gradient_mesh(const std::vector<coons_patch>& patches) override;

						bool draw_box_shadow(const box_shadow& s) override;

						void draw_glyphs(point origin, const glyph_run& run, const paint& p, const color& solid) override;

						void draw_text_layout(point origin, IDWriteTextLayout* layout, const paint& p) override;

						void draw_bitmap(bitmap& b, const rect& dst, float opacity, interpolation filter, const rect* source) override
						{
							if(!usable() || !bitmap_quad(b, dst, opacity, filter, source)) refused("draw_bitmap");
						}

						void draw_image(image& img, const point* offset, const rect* source, interpolation filter, composite mode) override
						{
							if(!usable() || !image_quad(img, offset, source, filter, mode)) refused("draw_image");
						}

						void push_clip(const rect& r, bool aliased) override;

						void pop_clip() override;

						void push_layer(const layer& l) override;
						void pop_layer() override;

						bitmap_ptr create_bitmap(uint32_t width, uint32_t height, const bitmap_options& o, const void* pixels,
						                         uint32_t pitch) override;

						bitmap_ptr create_drawn_bitmap(uint32_t width, uint32_t height, const std::function<void(context&)>& draw) override;

						effect_ptr create_effect(effect::kind k) override { return std::make_shared<gpu_effect>(k); }

						bitmap_ptr create_bitmap(ID3D11Texture2D* texture, const bitmap_options& o) override;

						std::shared_ptr<image> record(const std::function<void(context&)>& draw) override;

					private:
						dg::api m_api;
						uint64_t m_generation = 0;
						point m_origin;
						// the transform as set, and as it takes user space to the target's pixels
						matrix m_user;
						matrix m_transform;
						primitive_blend m_blend = primitive_blend::source_over;
						text_antialias m_text_antialias = text_antialias::standard;

						// As in Direct2D, a clip applies only to the target it was pushed on.
						struct clip
						{
								rect area;
								const gpu_texture* target = nullptr;
						};

						std::vector<clip> m_clips;
						bool m_drawing = false;
						texture_ptr m_target;

						// A layer: a texture as large as the target under it.
						struct layer_entry
						{
								texture_ptr texture;
								texture_ptr parent;
								// the device pixels it can change
								raster::area area;
								float opacity = 1;
								bool masked = false;
								bool aliased = false;
								std::vector<raster::line> mask;
								fill_rule rule = fill_rule::nonzero;
								// the content's alpha is multiplied by it, in the space of transform
								std::shared_ptr<paint> opacity_paint;
								matrix transform;
						};

						std::vector<layer_entry> m_layer_stack;
						// composited in the batch
						std::vector<texture_ptr> m_spent_layers;

						// how a run of the batch meets the target
						enum class blending : uint8_t
						{
							over,
							copy,
							add,
							min,
							max,
							// the target's alpha and colour multiplied by the source's alpha
							mask,
							// quads of plain.hlsl
							plain_over,
							plain_copy
						};

						struct run
						{
								uint32_t first = 0;
								uint32_t count = 0;
								texture_ptr texture;
								bool nearest = false;
								blending blend = blending::over;
						};

						std::vector<instance> m_batch;
						std::vector<run> m_runs;
						// the batch as it goes to the GPU
						std::vector<instance>* m_planned = nullptr;
						std::vector<run> m_planned_runs;
						std::vector<uint8_t> m_hidden;
						// a run's blending when it doesn't copy
						blending m_run_blend = blending::over;

						// gradients: their rows in the ramp texture, made when the batch is drawn
						std::map<std::string, uint32_t> m_ramp_rows;
						uint32_t m_ramp_used = 0;
						std::vector<std::pair<uint32_t, std::vector<float>>> m_ramp_writes;

						// the device the ramp was made on lives as long as the ramp
						std::shared_ptr<backend> m_ramp_owner;
						std::unique_ptr<dg::texture> m_ramp;

						std::vector<glyph_atlas::key> m_glyph_keys;
						std::vector<glyph_atlas::entry> m_glyph_entries;
						std::vector<std::pair<int, int>> m_glyph_pixels;

						std::vector<raster::line> m_lines;
						raster::coverage m_cover;

						// strips' alpha for the batch, four rows a shelf
						std::vector<uint8_t> m_strip_pixels;
						int m_strip_x = 0;
						int m_strip_y = 0;

						filter_runner m_filters;

						bool cubic_quad(bitmap& b, gpu_texture* t, const rect& dst, const rect& s, float opacity, bool high_quality);
						void linear_quad(bitmap& b, gpu_texture* t, const rect& dst, const rect& s, float opacity, bool nearest);
						bool composited_image(filtered f, const raster::area& shown, int ox, int oy, composite mode);
						bool image_quad(image& img, const point* offset, const rect* source, interpolation filter, composite mode);
						// what img is in pixels: a bitmap's texture, an effect run here or a recording
						bool image_pixels(image& img, filtered& out);
						// f's pixels in shown, image pixel p at user point p + moved, under the transform
						void transformed_image(const filtered& f, const raster::area& shown, point moved, bool nearest);

						bool gpu_layer(const layer& l, layer_entry& e);
						texture_ptr layer_texture(uint32_t width, uint32_t height);
						void composite_layer(const layer_entry& e);
						void apply_opacity_paint(const layer_entry& e);
						// what draw does, origin at the bitmap's top left
						bitmap_ptr drawn_bitmap(uint32_t width, uint32_t height, point origin, const std::function<void(context&)>& draw);
						// whole device pixels r showing the same pixels of t
						instance& texture_quad(gpu_texture* t, const rect& r, bool copy);

						// the clips of the current target, together
						const rect* current_clip() const;

						bool usable();

						static bool stroke_ok(const stroke* s)
						{
							return !s || (s->dashes.empty() && !s->hairline && s->line_join == join::miter && s->miter_limit >= 1.5f);
						}

						bool paint_ok(const paint& p);
						// the texture a pattern paint reads; null for other paints
						texture_ptr paint_texture(const paint& p) const;
						void set_paint_matrix(instance& i, const paint& p, const matrix* to_shape);

						// a call that draws nothing, counted with m_why for YURBA_DRAW_LOG
						void refused(const char* what);

						// why the last call couldn't be drawn
						mutable const char* m_why = nullptr;

						instance& add(gpu_texture* texture, bool nearest, bool copy);

						static void set_rect(instance& i, const rect& r);

						static void set_identity(instance& i)
						{
							i.m[0] = 1;
							i.m[3] = 1;
						}

						void set_transform(instance& i) const;

						bool shape(const rect& r, float rx, float ry, float stroke_width, const paint& p);

						// the paint's flags; to_shape takes the quad's space to the shape's
						uint32_t set_paint(instance& i, const paint& p, const matrix* to_shape);

						// a fill or, with width > 0, a stroke, rasterized here: whole runs as spans, the rest as strips of alpha
						bool path_cover(const path& s, const paint& p, float width, const stroke* style, bool whole = false);

						// the target within the clip, in whole pixels
						raster::area clip_area() const;

						// w columns of a strip from column x, copied into the strip texture; the caller adds the paint
						instance& add_strip(const raster::strip& st, int x, int w, gpu_texture* texture);
						// rows of bytes into the strip texture, drawn over r; at most raster::k_rows rows
						instance& add_band(const uint8_t* from, size_t stride, int bytes, int rows, const rect& r, gpu_texture* texture);

						bool bitmap_quad(bitmap& b, const rect& dst, float opacity, interpolation filter, const rect* source);

						// a quad per glyph from the atlas, at whole device pixels; only for scale and translation
						bool glyphs(point origin, const glyph_run& run, const paint& p);
						bool atlas_glyphs(point origin, const glyph_run& run, const paint& p);
						bool mask_glyphs(point origin, const glyph_run& run, const paint& p);

						uint32_t ramp_row(const std::vector<gradient_stop>& stops);

						void flush_gpu();

						// the effect runner and the backend's device, with the batch drawn and the device lock held by the caller
						std::shared_ptr<backend> device_for_filters();

						// the batch without what is hidden and with plain quads where they do
						void plan(std::vector<instance>& out);
						void put(const instance& i, const run& r, blending blend);
						void split(const instance& i, const run& r, const rect& target);

						void render(const std::shared_ptr<backend>& owner);
				};
			} // namespace gpu_backend
		} // namespace draw
	} // namespace display
} // namespace yurba
