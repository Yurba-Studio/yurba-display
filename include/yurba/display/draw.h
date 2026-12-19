#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <vector>

struct HDC__;
struct HWND__;
struct ID3D11Texture2D;
struct IDWriteFactory5;
struct IDWriteFontFace;
struct IDWriteTextLayout;

namespace yurba
{
	namespace display
	{
		class video_source;

		namespace gpu
		{
			class device;
			class texture;
		} // namespace gpu

		namespace draw
		{
			struct point
			{
					float x = 0;
					float y = 0;
			};

			struct size
			{
					float width = 0;
					float height = 0;
			};

			struct rect
			{
					float left = 0;
					float top = 0;
					float right = 0;
					float bottom = 0;

					float width() const { return right - left; }

					float height() const { return bottom - top; }

					bool empty() const { return right <= left || bottom <= top; }

					static rect infinite();
			};

			// Row vectors: x' = x * m11 + y * m21 + dx.
			struct matrix
			{
					float m11 = 1;
					float m12 = 0;
					float m21 = 0;
					float m22 = 1;
					float dx = 0;
					float dy = 0;

					static matrix scale(float x, float y);
					static matrix translation(float x, float y);
					// clockwise in degrees about center
					static matrix rotation(float degrees, point center = {});

					// this, then m
					matrix operator*(const matrix& m) const;

					point apply(point p) const;
					// the bounds of r once transformed
					rect bounds(const rect& r) const;
					bool invert();

					bool axis_aligned() const { return m12 == 0 && m21 == 0; }

					bool identity() const { return m11 == 1 && m12 == 0 && m21 == 0 && m22 == 1 && dx == 0 && dy == 0; }
			};

			// Not premultiplied, 0..1.
			struct color
			{
					float r = 0;
					float g = 0;
					float b = 0;
					float a = 1;

					// 0xRRGGBB
					static color rgb(uint32_t v, float alpha = 1)
					{
						return {((v >> 16) & 0xff) / 255.f, ((v >> 8) & 0xff) / 255.f, (v & 0xff) / 255.f, alpha};
					}
			};

			enum class fill_rule
			{
				even_odd,
				nonzero
			};

			enum class combine
			{
				unite,
				intersect,
				xor_,
				exclude
			};

			// A rectangle with an elliptic radius per corner: top left, top right, bottom right, bottom left. Radii that
			// overlap are already scaled down.
			struct rounded_box
			{
					rect r;
					size radii[4];
			};

			// A shape, shared by its copies. Each backend makes its own form of it once and keeps it with the shape.
			class path
			{
				public:
					struct segment
					{
							enum kind_t
							{
								line,
								cubic,
								arc
							} kind = line;

							point p[3];
							size radii;
							float rotation = 0;
							bool clockwise = true;
							bool large = false;
					};

					struct figure
					{
							point start;
							std::vector<segment> segments;
							bool closed = false;
					};

					path();
					static path from_rect(const rect& r);
					static path from_ellipse(point center, float rx, float ry);
					static path from_rounded_rect(const rect& r, float rx, float ry);
					static path from_rounded_box(const rounded_box& b);
					// the parts filled together, so with even_odd an inner part cuts a hole in an outer one
					static path from_group(const std::vector<path>& parts, fill_rule rule);
					path transformed(const matrix& m) const;
					path combined(const path& other, combine mode) const;

					void move_to(point p);
					void line_to(point p);
					void cubic_to(point c1, point c2, point end);
					// an elliptical arc to end, as in SVG; rotation in degrees
					void arc_to(point end, size radii, float rotation, bool clockwise, bool large);
					// an open figure stays open when filled, as an implicitly closed one
					void close();
					void set_fill_rule(fill_rule rule);
					// taken as it is, an empty figure too
					void add_figure(const figure& f);

					bool empty() const;
					// in the space m takes the shape to; with stroke_width > 0 the stroked outline's
					rect bounds(const matrix& m = {}, float stroke_width = 0, const struct stroke* style = nullptr) const;
					bool fill_contains(point p, const matrix& m = {}) const;
					bool stroke_contains(point p, float width, const struct stroke* style = nullptr, const matrix& m = {}) const;

					enum class kind
					{
						figures,
						rect,
						ellipse,
						rounded_rect,
						group,
						transformed,
						combined,
						// made by a backend's own API; only that backend draws it
						native
					};

					struct data
					{
							kind type = kind::figures;
							fill_rule rule = fill_rule::nonzero;
							std::vector<figure> figures;
							rect box;
							point center;
							float rx = 0;
							float ry = 0;
							std::vector<path> parts;
							matrix transform;
							combine mode = combine::unite;

							// the backend's form of the shape
							std::mutex lock;
							std::shared_ptr<void> made;
					};

					const data& shape() const { return *m; }

					data& shape_for_backend() const { return *m; }

				private:
					std::shared_ptr<data> m;
					// writes go to a copy when others share the shape
					data& own();
			};

			enum class cap
			{
				flat,
				square,
				round,
				triangle
			};

			enum class join
			{
				miter,
				bevel,
				round,
				miter_or_bevel
			};

			struct stroke
			{
					cap start = cap::flat;
					cap end = cap::flat;
					cap dash_cap = cap::flat;
					join line_join = join::miter;
					float miter_limit = 10;
					// in stroke widths
					std::vector<float> dashes;
					float dash_offset = 0;
					// the width stays one device pixel whatever the transform
					bool hairline = false;
			};

			enum class extend
			{
				clamp,
				wrap,
				mirror
			};

			enum class interpolation
			{
				nearest,
				linear,
				cubic,
				multi_sample_linear,
				anisotropic,
				high_quality_cubic
			};

			struct gradient_stop
			{
					float offset = 0;
					color c;
			};

			class image;
			class bitmap;
			using bitmap_ptr = std::shared_ptr<bitmap>;

			struct paint
			{
					enum kind_t
					{
						solid,
						linear,
						radial,
						pattern
					} kind = solid;

					color c;
					float opacity = 1;
					matrix transform;

					std::vector<gradient_stop> stops;
					extend spread = extend::clamp;
					// linear: start, end
					point start;
					point end;
					// radial: the ellipse and the gradient origin's offset from its center
					point center;
					point origin_offset;
					float rx = 0;
					float ry = 0;

					// pattern: the bitmap repeated from its own origin
					std::shared_ptr<bitmap> pattern_bitmap;
					extend extend_x = extend::clamp;
					extend extend_y = extend::clamp;
					interpolation filter = interpolation::linear;

					static paint of(const color& c)
					{
						paint p;
						p.c = c;
						return p;
					}
			};

			enum class alpha
			{
				premultiplied,
				ignore,
				straight
			};

			// Something a context draws: a bitmap or an effect's output.
			class image
			{
				public:
					virtual ~image() = default;
			};

			struct bitmap_options
			{
					// a context may draw into it
					bool target = false;
					// map() may read it; it can't be drawn then
					bool cpu_read = false;
					bool cannot_draw = false;
					// of a Direct3D 11 texture: every pixel is drawn each time, so what it held isn't needed
					bool overwritten = false;
					alpha mode = alpha::premultiplied;
			};

			class bitmap : public image
			{
				public:
					// pixels
					virtual uint32_t width() const = 0;
					virtual uint32_t height() const = 0;
					virtual alpha alpha_mode() const = 0;
					virtual bool copy_from(const point* at, bitmap& from, const rect* source) = 0;
					// width x height pixels of 4 bytes, rows pitch bytes apart, at x, y
					virtual bool write(uint32_t x, uint32_t y, uint32_t width, uint32_t height, const void* pixels, uint32_t pitch) = 0;
					// a cpu_read bitmap's pixels until unmap()
					virtual const uint8_t* map(uint32_t& pitch) = 0;
					virtual void unmap() = 0;
			};

			enum class blend_mode
			{
				multiply,
				screen,
				darken,
				lighten,
				dissolve,
				color_burn,
				linear_burn,
				darker_color,
				lighter_color,
				color_dodge,
				linear_dodge,
				overlay,
				soft_light,
				hard_light,
				vivid_light,
				linear_light,
				pin_light,
				hard_mix,
				difference,
				exclusion,
				hue,
				saturation,
				color,
				luminosity,
				subtract,
				division
			};

			enum class composite
			{
				source_over,
				destination_over,
				source_in,
				destination_in,
				source_out,
				destination_out,
				source_atop,
				destination_atop,
				xor_,
				plus,
				source_copy,
				bounded_source_copy,
				mask_invert
			};

			// A step of an image filter; inputs are bitmaps or other effects.
			class effect : public image
			{
				public:
					enum class kind
					{
						gaussian_blur,
						shadow,
						color_matrix,
						opacity,
						crop,
						affine,
						blend,
						composite,
						alpha_mask,
						directional_blur,
						table_transfer,
						morphology,
						arithmetic
					};

					virtual void set_input(uint32_t index, image* input) = 0;
					// gaussian_blur, shadow, directional_blur
					virtual void set_blur(float standard_deviation) = 0;
					// gaussian_blur: hard edges keep the image's bounds; shadow: its color
					virtual void set_hard_border(bool hard) = 0;
					virtual void set_shadow_color(const color& c) = 0;
					// shadow: slower and closer to a true gaussian
					virtual void set_shadow_quality(bool quality) = 0;
					// color_matrix: 5 rows of 4, row 5 is the offset; clamp_output keeps colors within 0..1
					virtual void set_color_matrix(const float (&m)[20], bool clamp_output) = 0;
					virtual void set_opacity(float opacity) = 0;
					virtual void set_crop(const rect& r) = 0;
					virtual void set_affine(const matrix& m, interpolation filter) = 0;
					virtual void set_blend(blend_mode mode) = 0;
					virtual void set_composite(composite mode) = 0;
					// directional_blur: along y, not x
					virtual void set_vertical(bool vertical) = 0;
					// table_transfer: what each of 256 values of a straight r, g, b and a becomes
					virtual void set_tables(const float (&tables)[4][256]) = 0;
					// morphology: each channel's largest (dilate) or smallest value within rx, ry pixels, 49 at most
					virtual void set_morphology(int rx, int ry, bool dilate) = 0;
					// arithmetic: k[0] * s * d + k[1] * s + k[2] * d + k[3], premultiplied; d is input 0, s input 1
					virtual void set_arithmetic(const float (&k)[4]) = 0;
			};

			using effect_ptr = std::shared_ptr<effect>;

			enum class primitive_blend
			{
				source_over,
				copy,
				min,
				add,
				max
			};

			enum class text_antialias
			{
				standard,
				cleartype,
				grayscale,
				aliased
			};

			// A Coons patch of a gradient mesh: its four edges as cubic curves and a color at each corner.
			struct coons_patch
			{
					// p0 to p3 the top edge, p3 to p6 the right, p6 to p9 the bottom back, p9 to p0 the left back
					point p[12];
					color corner[4];
					// top, left, bottom, right
					bool antialiased[4] = {true, true, true, true};
			};

			struct glyph_offset
			{
					float advance = 0;
					float ascender = 0;
			};

			// Shaped glyphs of one DirectWrite face: DirectWrite is the font system of every backend.
			struct glyph_run
			{
					IDWriteFontFace* face = nullptr;
					float em = 0;
					uint8_t bidi_level = 0;
					// the face has color glyphs
					bool color = false;
					uint32_t count = 0;
					const uint16_t* glyphs = nullptr;
					const float* advances = nullptr;
					const glyph_offset* offsets = nullptr;
			};

			// the process's DirectWrite factory, for fonts and text layouts
			IDWriteFactory5* dwrite_factory();

			// none for a run without glyphs
			std::optional<path> glyph_outline(const glyph_run& run, point origin);

			class context;
			// the source's frame as a bitmap of c; null without a frame on c's device
			bitmap_ptr video_bitmap(context& c, video_source& source);
			// draws the frame into dst and tells the source the size it was drawn at
			void draw_video(context& c, video_source& source, const rect& dst);

			// A CSS box shadow: the shape blurred by a gaussian of sigma, drawn outside the box, or inside it when inset (the
			// shape is then the hole).
			struct box_shadow
			{
					rounded_box shape;
					rounded_box box;
					float sigma = 0;
					color c;
					bool inset = false;
			};

			struct layer
			{
					rect content = rect::infinite();
					// the content is clipped to it, in the space mask_transform takes it to
					const path* mask = nullptr;
					bool mask_aliased = false;
					matrix mask_transform;
					float opacity = 1;
					// the content's alpha is multiplied by it
					const paint* opacity_paint = nullptr;
					bool from_background = false;
			};

			// Draws into a bitmap. One thread uses a context at a time.
			class context
			{
				public:
					virtual ~context() = default;

					virtual void begin_draw() = 0;
					// false if the device was lost: what was drawn since begin_draw() is gone
					virtual bool end_draw() = 0;
					// nothing draws while it is null
					virtual void set_target(image* target) = 0;
					// only for what reads the pixels outside of this interface: reads through it see all that was drawn
					virtual void flush() = 0;
					// tags what the context makes; 0 when its device is lost
					virtual uint64_t generation() const = 0;

					virtual void set_transform(const matrix& m) = 0;
					virtual matrix transform() const = 0;
					virtual void set_primitive_blend(primitive_blend b) = 0;
					virtual void set_text_antialias(text_antialias mode) = 0;

					virtual void clear(const color& c) = 0;
					virtual void fill_rect(const rect& r, const paint& p) = 0;
					virtual void stroke_rect(const rect& r, const paint& p, float width, const stroke* style = nullptr) = 0;
					virtual void fill_path(const path& shape, const paint& p) = 0;
					virtual void stroke_path(const path& shape, const paint& p, float width, const stroke* style = nullptr) = 0;
					virtual void fill_rounded_rect(const rect& r, float rx, float ry, const paint& p) = 0;
					virtual void stroke_rounded_rect(const rect& r, float rx, float ry, const paint& p, float width,
					                                 const stroke* style = nullptr) = 0;
					virtual void draw_line(point from, point to, const paint& p, float width, const stroke* style = nullptr) = 0;
					virtual void fill_ellipse(point center, float rx, float ry, const paint& p) = 0;
					virtual void stroke_ellipse(point center, float rx, float ry, const paint& p, float width,
					                            const stroke* style = nullptr) = 0;
					virtual void draw_gradient_mesh(const std::vector<coons_patch>& patches) = 0;

					virtual void draw_box_shadow(const box_shadow& s) = 0;

					// solid: the color of glyphs that take no other paint (SVG glyphs), its alpha scales color layers
					virtual void draw_glyphs(point origin, const glyph_run& run, const paint& p, const color& solid) = 0;
					virtual void draw_text_layout(point origin, IDWriteTextLayout* layout, const paint& p) = 0;
					virtual void draw_bitmap(bitmap& b, const rect& dst, float opacity = 1, interpolation filter = interpolation::linear,
					                         const rect* source = nullptr) = 0;
					// the image's own origin at offset (or 0, 0)
					virtual void draw_image(image& img, const point* offset = nullptr, const rect* source = nullptr,
					                        interpolation filter = interpolation::linear, composite mode = composite::source_over) = 0;

					virtual void push_clip(const rect& r, bool aliased = false) = 0;
					virtual void pop_clip() = 0;
					virtual void push_layer(const layer& l) = 0;
					virtual void pop_layer() = 0;

					virtual bitmap_ptr create_bitmap(uint32_t width, uint32_t height, const bitmap_options& options,
					                                 const void* pixels = nullptr, uint32_t pitch = 0) = 0;
					// what draw does on a transparent bitmap; may be called between begin_draw() and end_draw()
					virtual bitmap_ptr create_drawn_bitmap(uint32_t width, uint32_t height, const std::function<void(context&)>& draw) = 0;
					virtual effect_ptr create_effect(effect::kind k) = 0;
					// a bitmap over a BGRA texture of the device, such as a swap chain's buffer
					virtual bitmap_ptr create_bitmap(ID3D11Texture2D* texture, const bitmap_options& options) = 0;
					// what draw does, kept to be drawn as an image; outside begin_draw()
					virtual std::shared_ptr<image> record(const std::function<void(context&)>& draw) = 0;
			};

			// A window's frame presented through a flip-model swap chain; WM_PAINT draws nothing.
			class window_surface
			{
				public:
					virtual ~window_surface() = default;

					// device px; complete() is false after the frame was recreated, so everything must be drawn
					virtual bool prepare(uint32_t width, uint32_t height) = 0;
					virtual bool complete() const = 0;
					virtual void set_complete() = 0;
					virtual bitmap_ptr frame() = 0;
					virtual uint32_t width() const = 0;
					virtual uint32_t height() const = 0;

					// end_draw() is false if the device was lost; the next prepare() recreates everything
					virtual context* begin_draw() = 0;
					virtual bool end_draw() = 0;

					// device px; false means everything must be drawn
					virtual bool scroll(int dx, int dy) = 0;
					virtual bool present() = 0;

					// shown briefly while the window grows
					virtual void set_margin_color(const color& c) = 0;
					// extra buffer px kept for a growing window; call before the first present()
					virtual void set_margin(uint32_t px) = 0;
					virtual void release() = 0;
					// drawn over the frame on every present(); frame is what backdrop filters read
					virtual void set_overlay(std::function<void(context& c, const bitmap_ptr& frame)> fn) = 0;
			};

			// Draws in software into a GDI device context, opaque at 96 dpi, so ClearType text matches GDI's.
			class dc_target
			{
				public:
					virtual ~dc_target() = default;

					// the context drawing the dc's pixels from left, top to right, bottom; end_draw() writes them back
					virtual context* bind(HDC__* dc, int left, int top, int right, int bottom) = 0;
			};

			// A picture the program whose device is drawn on (device::use_device) samples: a copy of a bitmap,
			// changed whole between two of the program's frames.
			class shared_picture
			{
				public:
					virtual ~shared_picture() = default;

					// parts of from, a bitmap of this size, in whole pixels; false: the device was lost
					virtual bool update(bitmap& from, const std::vector<rect>& parts) = 0;
					// for gpu::device::view_of, once update() was called
					virtual std::shared_ptr<display::gpu::texture> texture() const = 0;
			};

			// Keeps other threads' drawing out while this thread uses the device's D3D objects.
			class device_lock
			{
				public:
					device_lock();
					~device_lock();
					device_lock(const device_lock&) = delete;
					device_lock& operator=(const device_lock&) = delete;

				private:
					void* m_lock = nullptr;
			};

			// The process's drawing device. A lost device is made again and generation() changes; what an older generation
			// made must not be used.
			class device
			{
				public:
					static device& get();
					// the one that draws in memory, whatever get() is
					static device& software_device();
					// before the first get(): a given GPU (a game's, so shared textures stay on one GPU)
					static void prefer_adapter(uint64_t luid);

					// Draws on a program's own Direct3D 12 or Vulkan device from now on, through a device of its own that shares it
					// (gpu::device::share), or with null as before. Everything made earlier is of an older generation. Called on
					// host's thread while no other thread draws; host may go at any time after. false: it can't be shared,
					// drawing is as with null.
					static bool use_device(display::gpu::device* host);
					// it draws on a program's device
					static bool hosted();

					virtual ~device() = default;

					// (HighPart << 32) | LowPart
					virtual uint64_t adapter_luid() = 0;
					// this process's GPU memory: local (system memory on an integrated GPU) and non-local
					virtual void gpu_memory(uint64_t& local, uint64_t& non_local) = 0;

					virtual uint64_t generation() const = 0;
					// after end_draw() was false or a swap chain was lost
					virtual void lost(uint64_t generation) = 0;
					virtual uint32_t max_bitmap_size() = 0;
					// no GPU: drawing in software
					virtual bool software() const = 0;
					// frees caches unused for unused_ms; any thread
					virtual void trim(uint32_t unused_ms) = 0;

					// lets go of the pictures kept for later drawings (shadows) and unused for unused_ms; cheap, any thread
					virtual void drop_unused(uint32_t unused_ms) {}

					// this thread's context, made on first use
					virtual context& thread_context() = 0;
					virtual std::unique_ptr<context> new_context() = 0;
					// draws into width x height premultiplied BGRA pixels without the GPU
					virtual bool paint_pixels(uint32_t* pixels, int width, int height, const std::function<void(context&)>& draw) = 0;
					virtual std::unique_ptr<window_surface> create_window_surface(HWND__* hwnd) = 0;
					virtual std::unique_ptr<dc_target> create_dc_target() = 0;

					// null when not drawing on a program's device
					virtual std::unique_ptr<shared_picture> create_shared_picture(uint32_t width, uint32_t height) { return nullptr; }
			};
		} // namespace draw
	} // namespace display
} // namespace yurba
