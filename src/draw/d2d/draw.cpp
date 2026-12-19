#include "native.h"
#include "shadow_cache.h"
#include "../box_shadow.h"
#include "../gpu/gpu.h"
#include "../cpu/cpu.h"

#include <yurba/display/video.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <map>
#include <mutex>
#include <string>

namespace yurba
{
	namespace display
	{
		namespace draw
		{
			namespace d2d
			{
				namespace
				{
					using shared = display::d2d::shared;

					std::shared_ptr<void> hold(IUnknown* object)
					{
						return std::shared_ptr<void>(object,
						                             [](void* p)
						                             {
														 if(p) static_cast<IUnknown*>(p)->Release();
													 });
					}

					ComPtr<ID2D1Geometry> make_geometry(const path::data& d)
					{
						ID2D1Factory5* f = shared::get().factory();
						ComPtr<ID2D1Geometry> ret;
						if(!f) return ret;

						switch(d.type)
						{
						case path::kind::rect:
						{
							ComPtr<ID2D1RectangleGeometry> g;
							f->CreateRectangleGeometry(to_d2d(d.box), &g);
							ret = g;
							break;
						}
						case path::kind::ellipse:
						{
							ComPtr<ID2D1EllipseGeometry> g;
							f->CreateEllipseGeometry(D2D1::Ellipse(to_d2d(d.center), d.rx, d.ry), &g);
							ret = g;
							break;
						}
						case path::kind::rounded_rect:
						{
							ComPtr<ID2D1RoundedRectangleGeometry> g;
							f->CreateRoundedRectangleGeometry(D2D1::RoundedRect(to_d2d(d.box), d.rx, d.ry), &g);
							ret = g;
							break;
						}
						case path::kind::group:
						{
							std::vector<ID2D1Geometry*> parts;
							for(const path& p : d.parts)
							{
								if(ID2D1Geometry* g = native(p)) parts.push_back(g);
							}

							ComPtr<ID2D1GeometryGroup> g;
							f->CreateGeometryGroup(static_cast<D2D1_FILL_MODE>(d.rule), parts.data(), static_cast<UINT32>(parts.size()),
							                       &g);
							ret = g;
							break;
						}
						case path::kind::transformed:
						{
							ID2D1Geometry* source = d.parts.empty() ? nullptr : native(d.parts[0]);
							ComPtr<ID2D1TransformedGeometry> g;
							if(source) f->CreateTransformedGeometry(source, to_d2d(d.transform), &g);
							ret = g;
							break;
						}
						case path::kind::combined:
						{
							ID2D1Geometry* a = d.parts.size() < 2 ? nullptr : native(d.parts[0]);
							ID2D1Geometry* b = d.parts.size() < 2 ? nullptr : native(d.parts[1]);
							ComPtr<ID2D1PathGeometry1> g;
							ComPtr<ID2D1GeometrySink> sink;
							if(!a || !b || FAILED(f->CreatePathGeometry(&g)) || FAILED(g->Open(&sink))) break;

							a->CombineWithGeometry(b, static_cast<D2D1_COMBINE_MODE>(d.mode), nullptr, sink.Get());
							if(SUCCEEDED(sink->Close())) ret = g;
							break;
						}
						case path::kind::figures:
						{
							ComPtr<ID2D1PathGeometry1> g;
							ComPtr<ID2D1GeometrySink> sink;
							if(FAILED(f->CreatePathGeometry(&g)) || FAILED(g->Open(&sink))) break;

							sink->SetFillMode(static_cast<D2D1_FILL_MODE>(d.rule));
							for(const path::figure& fig : d.figures)
							{
								sink->BeginFigure(to_d2d(fig.start), D2D1_FIGURE_BEGIN_FILLED);
								for(const path::segment& s : fig.segments)
								{
									switch(s.kind)
									{
									case path::segment::line:
										sink->AddLine(to_d2d(s.p[0]));
										break;
									case path::segment::cubic:
										sink->AddBezier(D2D1::BezierSegment(to_d2d(s.p[0]), to_d2d(s.p[1]), to_d2d(s.p[2])));
										break;
									case path::segment::arc:
										sink->AddArc(D2D1::ArcSegment(
											to_d2d(s.p[0]), D2D1::SizeF(s.radii.width, s.radii.height), s.rotation,
											s.clockwise ? D2D1_SWEEP_DIRECTION_CLOCKWISE : D2D1_SWEEP_DIRECTION_COUNTER_CLOCKWISE,
											s.large ? D2D1_ARC_SIZE_LARGE : D2D1_ARC_SIZE_SMALL));
										break;
									}
								}

								sink->EndFigure(fig.closed ? D2D1_FIGURE_END_CLOSED : D2D1_FIGURE_END_OPEN);
							}

							if(SUCCEEDED(sink->Close())) ret = g;
							break;
						}
						case path::kind::native:
							break;
						}

						return ret;
					}

					// Direct2D holds back what is drawn until a flush. An effect or a copy reading a bitmap before that would miss
					// its last drawing, and one overwriting it would change what earlier draws show. So each image knows the batch
					// (what a context drew between two flushes) that last drew into it and the one that last read it.
					struct image_use
					{
							std::atomic<uint64_t> written{0};
							std::atomic<uint64_t> read{0};
							// an effect's
							std::vector<std::shared_ptr<image_use>> inputs;
					};

					// flushes the context of this thread that still holds the batch back, if one does
					void flush_batch(uint64_t batch);

					// each image once, however many ways an effect graph leads to it
					void collect(image_use& use, std::vector<image_use*>& out)
					{
						if(std::find(out.begin(), out.end(), &use) != out.end()) return;

						out.push_back(&use);
						for(const auto& input : use.inputs)
						{
							if(input) collect(*input, out);
						}
					}

					class d2d_bitmap : public bitmap
					{
						public:
							explicit d2d_bitmap(ComPtr<ID2D1Bitmap1> b) : m_bitmap(std::move(b))
							{
								const D2D1_SIZE_U s = m_bitmap->GetPixelSize();
								m_width = s.width;
								m_height = s.height;
							}

							uint32_t width() const override { return m_width; }

							uint32_t height() const override { return m_height; }

							alpha alpha_mode() const override
							{
								switch(m_bitmap->GetPixelFormat().alphaMode)
								{
								case D2D1_ALPHA_MODE_IGNORE:
									return alpha::ignore;
								case D2D1_ALPHA_MODE_STRAIGHT:
									return alpha::straight;
								default:
									return alpha::premultiplied;
								}
							}

							bool copy_from(const point* at, bitmap& from, const rect* source) override
							{
								D2D1_POINT_2U p = {};
								if(at) p = D2D1::Point2U(static_cast<UINT32>(at->x), static_cast<UINT32>(at->y));

								D2D1_RECT_U r = {};
								if(source)
									r = D2D1::RectU(static_cast<UINT32>(source->left), static_cast<UINT32>(source->top),
									                static_cast<UINT32>(source->right), static_cast<UINT32>(source->bottom));

								if(const auto* source_bitmap = dynamic_cast<d2d_bitmap*>(&from)) flush_batch(source_bitmap->m_use->written);
								before_overwrite();
								return SUCCEEDED(m_bitmap->CopyFromBitmap(at ? &p : nullptr, native(from), source ? &r : nullptr));
							}

							bool write(uint32_t x, uint32_t y, uint32_t width, uint32_t height, const void* pixels, uint32_t pitch) override
							{
								const D2D1_RECT_U r = D2D1::RectU(x, y, x + width, y + height);
								before_overwrite();
								return SUCCEEDED(m_bitmap->CopyFromMemory(&r, pixels, pitch));
							}

							const uint8_t* map(uint32_t& pitch) override
							{
								D2D1_MAPPED_RECT mapped = {};
								if(FAILED(m_bitmap->Map(D2D1_MAP_OPTIONS_READ, &mapped))) return nullptr;

								pitch = mapped.pitch;
								return mapped.bits;
							}

							void unmap() override { m_bitmap->Unmap(); }

							ID2D1Bitmap1* get() const { return m_bitmap.Get(); }

							const std::shared_ptr<image_use>& use() const { return m_use; }

						private:
							void before_overwrite()
							{
								flush_batch(m_use->read);
								flush_batch(m_use->written);
							}

							ComPtr<ID2D1Bitmap1> m_bitmap;
							std::shared_ptr<image_use> m_use = std::make_shared<image_use>();
							uint32_t m_width = 0;
							uint32_t m_height = 0;
					};

					// null for a recording
					std::shared_ptr<image_use> use_of(image& i);

					class d2d_effect : public effect
					{
						public:
							explicit d2d_effect(ComPtr<ID2D1Effect> e) : m_effect(std::move(e)) {}

							void set_input(uint32_t index, image* input) override
							{
								if(index >= m_effect->GetInputCount()) m_effect->SetInputCount(index + 1);
								m_effect->SetInput(index, input ? native(*input) : nullptr);

								if(index >= m_use->inputs.size()) m_use->inputs.resize(index + 1);
								m_use->inputs[index] = input ? use_of(*input) : nullptr;

								// now rather than when the effect is drawn: by then clips may be pushed, and a flush under them costs more
								if(m_use->inputs[index]) flush_batch(m_use->inputs[index]->written);
							}

							void set_blur(float standard_deviation) override
							{
								if(m_kind == kind::shadow)
									m_effect->SetValue(D2D1_SHADOW_PROP_BLUR_STANDARD_DEVIATION, standard_deviation);
								else if(m_kind == kind::directional_blur)
								{
									m_effect->SetValue(D2D1_DIRECTIONALBLUR_PROP_STANDARD_DEVIATION, standard_deviation);
									m_effect->SetValue(D2D1_DIRECTIONALBLUR_PROP_OPTIMIZATION, D2D1_DIRECTIONALBLUR_OPTIMIZATION_QUALITY);
								}
								else
									m_effect->SetValue(D2D1_GAUSSIANBLUR_PROP_STANDARD_DEVIATION, standard_deviation);
							}

							void set_hard_border(bool hard) override
							{
								const UINT32 property = m_kind == kind::directional_blur ? D2D1_DIRECTIONALBLUR_PROP_BORDER_MODE
								                                                         : D2D1_GAUSSIANBLUR_PROP_BORDER_MODE;
								m_effect->SetValue(property, hard ? D2D1_BORDER_MODE_HARD : D2D1_BORDER_MODE_SOFT);
							}

							void set_shadow_color(const color& c) override
							{
								m_effect->SetValue(D2D1_SHADOW_PROP_COLOR, D2D1::Vector4F(c.r, c.g, c.b, c.a));
							}

							void set_shadow_quality(bool quality) override
							{
								m_effect->SetValue(D2D1_SHADOW_PROP_OPTIMIZATION,
								                   quality ? D2D1_SHADOW_OPTIMIZATION_QUALITY : D2D1_SHADOW_OPTIMIZATION_BALANCED);
							}

							void set_color_matrix(const float (&m)[20], bool clamp_output) override
							{
								const D2D1_MATRIX_5X4_F matrix =
									D2D1::Matrix5x4F(m[0], m[1], m[2], m[3], m[4], m[5], m[6], m[7], m[8], m[9], m[10], m[11], m[12], m[13],
								                     m[14], m[15], m[16], m[17], m[18], m[19]);
								m_effect->SetValue(D2D1_COLORMATRIX_PROP_COLOR_MATRIX, matrix);
								if(clamp_output) m_effect->SetValue(D2D1_COLORMATRIX_PROP_CLAMP_OUTPUT, TRUE);
							}

							void set_opacity(float opacity) override { m_effect->SetValue(D2D1_OPACITY_PROP_OPACITY, opacity); }

							void set_crop(const rect& r) override
							{
								m_effect->SetValue(D2D1_CROP_PROP_RECT, D2D1::Vector4F(r.left, r.top, r.right, r.bottom));
							}

							void set_affine(const matrix& m, interpolation filter) override
							{
								m_effect->SetValue(D2D1_2DAFFINETRANSFORM_PROP_TRANSFORM_MATRIX, to_d2d(m));
								if(filter != interpolation::linear)
									m_effect->SetValue(D2D1_2DAFFINETRANSFORM_PROP_INTERPOLATION_MODE,
									                   static_cast<D2D1_2DAFFINETRANSFORM_INTERPOLATION_MODE>(filter));
							}

							void set_blend(blend_mode mode) override
							{
								m_effect->SetValue(D2D1_BLEND_PROP_MODE, static_cast<D2D1_BLEND_MODE>(mode));
							}

							void set_composite(composite mode) override
							{
								m_effect->SetValue(D2D1_COMPOSITE_PROP_MODE, static_cast<D2D1_COMPOSITE_MODE>(mode));
							}

							void set_vertical(bool vertical) override
							{
								m_effect->SetValue(D2D1_DIRECTIONALBLUR_PROP_ANGLE, vertical ? 90.0f : 0.0f);
							}

							void set_tables(const float (&tables)[4][256]) override
							{
								static const UINT32 properties[] = {D2D1_TABLETRANSFER_PROP_RED_TABLE, D2D1_TABLETRANSFER_PROP_GREEN_TABLE,
								                                    D2D1_TABLETRANSFER_PROP_BLUE_TABLE,
								                                    D2D1_TABLETRANSFER_PROP_ALPHA_TABLE};
								for(int channel = 0; channel < 4; ++channel)
								{
									m_effect->SetValue(properties[channel], reinterpret_cast<const BYTE*>(tables[channel]),
									                   static_cast<UINT32>(sizeof(tables[channel])));
								}
							}

							void set_morphology(int rx, int ry, bool dilate) override
							{
								m_effect->SetValue(D2D1_MORPHOLOGY_PROP_MODE,
								                   dilate ? D2D1_MORPHOLOGY_MODE_DILATE : D2D1_MORPHOLOGY_MODE_ERODE);
								m_effect->SetValue(D2D1_MORPHOLOGY_PROP_WIDTH, static_cast<UINT32>(2 * rx + 1));
								m_effect->SetValue(D2D1_MORPHOLOGY_PROP_HEIGHT, static_cast<UINT32>(2 * ry + 1));
							}

							void set_arithmetic(const float (&k)[4]) override
							{
								// Direct2D takes input 0 as the source
								m_effect->SetValue(D2D1_ARITHMETICCOMPOSITE_PROP_COEFFICIENTS, D2D1::Vector4F(k[0], k[2], k[1], k[3]));
								m_effect->SetValue(D2D1_ARITHMETICCOMPOSITE_PROP_CLAMP_OUTPUT, TRUE);
							}

							ID2D1Effect* get() const { return m_effect.Get(); }

							const std::shared_ptr<image_use>& use() const { return m_use; }

							kind m_kind = kind::opacity;

						private:
							ComPtr<ID2D1Effect> m_effect;
							std::shared_ptr<image_use> m_use = std::make_shared<image_use>();
					};

					std::shared_ptr<image_use> use_of(image& i)
					{
						if(auto* b = dynamic_cast<d2d_bitmap*>(&i)) return b->use();
						if(auto* e = dynamic_cast<d2d_effect*>(&i)) return e->use();
						return nullptr;
					}

					// Stop collections cost more to make than to draw; a context keeps them by their stops.
					std::string stops_key(const std::vector<gradient_stop>& stops, extend spread)
					{
						std::string key(reinterpret_cast<const char*>(stops.data()), stops.size() * sizeof(gradient_stop));
						key.push_back(static_cast<char>(spread));
						return key;
					}

					class d2d_recording : public image
					{
						public:
							explicit d2d_recording(ComPtr<ID2D1CommandList> list) : m_list(std::move(list)) {}

							ID2D1CommandList* get() const { return m_list.Get(); }

						private:
							ComPtr<ID2D1CommandList> m_list;
					};

					class d2d_context;

					// the contexts between begin_draw() and end_draw() on this thread
					thread_local std::vector<d2d_context*> t_drawing;

					class d2d_context : public context
					{
						public:
							d2d_context(ComPtr<ID2D1DeviceContext5> dc, uint64_t generation) : m_dc(std::move(dc)), m_generation(generation)
							{
							}

							~d2d_context() override { stopped(); }

							void begin_draw() override
							{
								m_dc->BeginDraw();
								started();
							}

							bool end_draw() override
							{
								const HRESULT hr = m_dc->EndDraw();
								stopped();
								if(hr == D2DERR_RECREATE_TARGET)
								{
									shared::get().device_lost(m_generation);
									return false;
								}
								return SUCCEEDED(hr);
							}

							void set_target(image* target) override
							{
								m_target = target ? use_of(*target) : nullptr;
								if(m_target) flush_batch(m_target->read);

								m_dc->SetTarget(target ? native(*target) : nullptr);
								if(m_target) m_target->written = m_batch;
							}

							void flush() override
							{
								m_dc->Flush();
								next_batch();
							}

							uint64_t batch() const { return m_batch; }

							// after BeginDraw and EndDraw, whoever called them
							void started()
							{
								next_batch();
								if(!m_drawing) t_drawing.push_back(this);
								m_drawing = true;
							}

							void stopped()
							{
								// a context outliving its thread must not touch the thread's list
								if(m_drawing) std::erase(t_drawing, this);
								m_drawing = false;
							}

							// a target set on the device context itself
							void target_is(const std::shared_ptr<d2d_bitmap>& target)
							{
								m_target = target ? target->use() : nullptr;
								if(m_target) m_target->written = m_batch;
							}

							// before img is drawn. This context draws its own bitmaps in order; only effects read ahead.
							void reading(image& img)
							{
								const std::shared_ptr<image_use> use = use_of(img);
								if(!use) return;

								if(use->inputs.empty())
								{
									if(use->written != m_batch) flush_batch(use->written);
									use->read = m_batch;
									return;
								}

								std::vector<image_use*> all;
								collect(*use, all);
								for(const image_use* u : all)
									flush_batch(u->written);
								for(image_use* u : all)
									u->read = m_batch;
							}

							uint64_t generation() const override { return m_generation; }

							void set_transform(const matrix& m) override { m_dc->SetTransform(to_d2d(m)); }

							matrix transform() const override
							{
								D2D1_MATRIX_3X2_F m;
								m_dc->GetTransform(&m);
								return from_d2d(m);
							}

							void set_primitive_blend(primitive_blend b) override
							{
								m_dc->SetPrimitiveBlend(static_cast<D2D1_PRIMITIVE_BLEND>(b));
							}

							void set_text_antialias(text_antialias mode) override
							{
								m_dc->SetTextAntialiasMode(static_cast<D2D1_TEXT_ANTIALIAS_MODE>(mode));
							}

							void clear(const color& c) override { m_dc->Clear(to_d2d(c)); }

							void fill_rect(const rect& r, const paint& p) override
							{
								if(ID2D1Brush* b = brush_of(p)) m_dc->FillRectangle(to_d2d(r), b);
							}

							void stroke_rect(const rect& r, const paint& p, float width, const stroke* style) override
							{
								if(ID2D1Brush* b = brush_of(p))
									m_dc->DrawRectangle(to_d2d(r), b, width, style ? stroke_style(*style).Get() : nullptr);
							}

							void fill_path(const path& shape, const paint& p) override
							{
								ID2D1Geometry* g = native(shape);
								ID2D1Brush* b = g ? brush_of(p) : nullptr;
								if(b) m_dc->FillGeometry(g, b);
							}

							void stroke_path(const path& shape, const paint& p, float width, const stroke* style) override
							{
								ID2D1Geometry* g = native(shape);
								ID2D1Brush* b = g ? brush_of(p) : nullptr;
								if(b) m_dc->DrawGeometry(g, b, width, style ? stroke_style(*style).Get() : nullptr);
							}

							void fill_ellipse(point center, float rx, float ry, const paint& p) override
							{
								if(ID2D1Brush* b = brush_of(p)) m_dc->FillEllipse(D2D1::Ellipse(to_d2d(center), rx, ry), b);
							}

							void stroke_ellipse(point center, float rx, float ry, const paint& p, float width, const stroke* style) override
							{
								if(ID2D1Brush* b = brush_of(p))
									m_dc->DrawEllipse(D2D1::Ellipse(to_d2d(center), rx, ry), b, width,
									                  style ? stroke_style(*style).Get() : nullptr);
							}

							void fill_rounded_rect(const rect& r, float rx, float ry, const paint& p) override
							{
								if(ID2D1Brush* b = brush_of(p)) m_dc->FillRoundedRectangle(D2D1::RoundedRect(to_d2d(r), rx, ry), b);
							}

							void stroke_rounded_rect(const rect& r, float rx, float ry, const paint& p, float width,
							                         const stroke* style) override
							{
								if(ID2D1Brush* b = brush_of(p))
									m_dc->DrawRoundedRectangle(D2D1::RoundedRect(to_d2d(r), rx, ry), b, width,
									                           style ? stroke_style(*style).Get() : nullptr);
							}

							void draw_line(point from, point to, const paint& p, float width, const stroke* style) override
							{
								if(ID2D1Brush* b = brush_of(p))
									m_dc->DrawLine(to_d2d(from), to_d2d(to), b, width, style ? stroke_style(*style).Get() : nullptr);
							}

							void draw_box_shadow(const box_shadow& s) override
							{
								if(s.c.a <= 0) return;

								const rect visible = visible_area();
								const auto idle = [this]() -> context*
								{
									return m_inner || make_inner() ? m_inner.get() : nullptr;
								};
								if(!draw_kept_shadow(*this, s, visible, idle)) draw_shadow_effect(*this, s, visible);
							}

							void draw_gradient_mesh(const std::vector<coons_patch>& patches) override
							{
								std::vector<D2D1_GRADIENT_MESH_PATCH> list;
								list.reserve(patches.size());
								auto edge = [](bool aa)
								{
									return aa ? D2D1_PATCH_EDGE_MODE_ANTIALIASED : D2D1_PATCH_EDGE_MODE_ALIASED;
								};
								for(const coons_patch& c : patches)
								{
									list.push_back(D2D1::GradientMeshPatchFromCoonsPatch(
										to_d2d(c.p[0]), to_d2d(c.p[1]), to_d2d(c.p[2]), to_d2d(c.p[3]), to_d2d(c.p[4]), to_d2d(c.p[5]),
										to_d2d(c.p[6]), to_d2d(c.p[7]), to_d2d(c.p[8]), to_d2d(c.p[9]), to_d2d(c.p[10]), to_d2d(c.p[11]),
										to_d2d(c.corner[0]), to_d2d(c.corner[1]), to_d2d(c.corner[2]), to_d2d(c.corner[3]),
										edge(c.antialiased[0]), edge(c.antialiased[1]), edge(c.antialiased[2]), edge(c.antialiased[3])));
								}

								ComPtr<ID2D1GradientMesh> mesh;
								if(!list.empty() &&
								   SUCCEEDED(m_dc->CreateGradientMesh(list.data(), static_cast<UINT32>(list.size()), &mesh)))
									m_dc->DrawGradientMesh(mesh.Get());
							}

							void draw_glyphs(point origin, const glyph_run& run, const paint& p, const color& solid) override
							{
								ID2D1Brush* brush = brush_of(p);
								if(!brush || !run.face || !run.count) return;

								DWRITE_GLYPH_RUN gr{};
								gr.fontFace = run.face;
								gr.fontEmSize = run.em;
								gr.glyphCount = run.count;
								gr.glyphIndices = run.glyphs;
								gr.glyphAdvances = run.advances;
								gr.glyphOffsets = reinterpret_cast<const DWRITE_GLYPH_OFFSET*>(run.offsets);
								gr.bidiLevel = run.bidi_level;
								const D2D1_POINT_2F at = to_d2d(origin);

								IDWriteFactory5* dw = shared::get().dwrite();
								ComPtr<IDWriteColorGlyphRunEnumerator1> layers;
								const DWRITE_GLYPH_IMAGE_FORMATS formats =
									DWRITE_GLYPH_IMAGE_FORMATS_TRUETYPE | DWRITE_GLYPH_IMAGE_FORMATS_CFF | DWRITE_GLYPH_IMAGE_FORMATS_COLR |
									DWRITE_GLYPH_IMAGE_FORMATS_SVG | DWRITE_GLYPH_IMAGE_FORMATS_PNG | DWRITE_GLYPH_IMAGE_FORMATS_JPEG |
									DWRITE_GLYPH_IMAGE_FORMATS_TIFF | DWRITE_GLYPH_IMAGE_FORMATS_PREMULTIPLIED_B8G8R8A8;
								if(!run.color || !dw ||
								   FAILED(dw->TranslateColorGlyphRun(at, &gr, nullptr, formats, DWRITE_MEASURING_MODE_NATURAL, nullptr, 0,
								                                     &layers)))
								{
									m_dc->DrawGlyphRun(at, &gr, brush, DWRITE_MEASURING_MODE_NATURAL);
									return;
								}

								BOOL more = FALSE;
								while(SUCCEEDED(layers->MoveNext(&more)) && more)
								{
									const DWRITE_COLOR_GLYPH_RUN1* cr = nullptr;
									if(FAILED(layers->GetCurrentRun(&cr)) || !cr) break;

									const D2D1_POINT_2F layer_at = D2D1::Point2F(cr->baselineOriginX, cr->baselineOriginY);
									switch(cr->glyphImageFormat)
									{
									case DWRITE_GLYPH_IMAGE_FORMATS_PNG:
									case DWRITE_GLYPH_IMAGE_FORMATS_JPEG:
									case DWRITE_GLYPH_IMAGE_FORMATS_TIFF:
									case DWRITE_GLYPH_IMAGE_FORMATS_PREMULTIPLIED_B8G8R8A8:
										m_dc->DrawColorBitmapGlyphRun(cr->glyphImageFormat, layer_at, &cr->glyphRun, cr->measuringMode,
										                              D2D1_COLOR_BITMAP_GLYPH_SNAP_OPTION_DEFAULT);
										break;
									case DWRITE_GLYPH_IMAGE_FORMATS_SVG:
									{
										ComPtr<ID2D1SolidColorBrush> one;
										if(FAILED(brush->QueryInterface(IID_PPV_ARGS(&one))))
											m_dc->CreateSolidColorBrush(to_d2d(solid), &one);
										m_dc->DrawSvgGlyphRun(layer_at, &cr->glyphRun, one.Get(), nullptr, cr->paletteIndex,
										                      cr->measuringMode);
										break;
									}
									default:
										if(cr->paletteIndex == 0xFFFF)
										{
											m_dc->DrawGlyphRun(layer_at, &cr->glyphRun, cr->glyphRunDescription, brush, cr->measuringMode);
										}
										else
										{
											ComPtr<ID2D1SolidColorBrush> layer;
											D2D1_COLOR_F c = cr->runColor;
											c.a *= solid.a;
											if(SUCCEEDED(m_dc->CreateSolidColorBrush(c, &layer)))
												m_dc->DrawGlyphRun(layer_at, &cr->glyphRun, cr->glyphRunDescription, layer.Get(),
												                   cr->measuringMode);
										}
										break;
									}
								}
							}

							void draw_text_layout(point origin, IDWriteTextLayout* layout, const paint& p) override
							{
								if(ID2D1Brush* b = brush_of(p); b && layout) m_dc->DrawTextLayout(to_d2d(origin), layout, b);
							}

							void draw_bitmap(bitmap& b, const rect& dst, float opacity, interpolation filter, const rect* source) override
							{
								const D2D1_RECT_F d = to_d2d(dst);
								D2D1_RECT_F s = {};
								if(source) s = to_d2d(*source);

								reading(b);
								m_dc->DrawBitmap(native(b), &d, opacity, static_cast<D2D1_INTERPOLATION_MODE>(filter),
								                 source ? &s : nullptr, nullptr);
							}

							void draw_image(image& img, const point* offset, const rect* source, interpolation filter,
							                composite mode) override
							{
								D2D1_POINT_2F o = {};
								if(offset) o = to_d2d(*offset);

								D2D1_RECT_F s = {};
								if(source) s = to_d2d(*source);

								reading(img);
								m_dc->DrawImage(native(img), offset ? &o : nullptr, source ? &s : nullptr,
								                static_cast<D2D1_INTERPOLATION_MODE>(filter), static_cast<D2D1_COMPOSITE_MODE>(mode));
							}

							void push_clip(const rect& r, bool aliased) override
							{
								m_dc->PushAxisAlignedClip(to_d2d(r),
								                          aliased ? D2D1_ANTIALIAS_MODE_ALIASED : D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
								add_clip(r);
							}

							void pop_clip() override
							{
								m_dc->PopAxisAlignedClip();
								drop_clip();
							}

							void push_layer(const layer& l) override
							{
								ComPtr<ID2D1Brush> opacity_brush;
								if(l.opacity_paint) opacity_brush = brush(*this, *l.opacity_paint);

								const D2D1_LAYER_PARAMETERS1 params = D2D1::LayerParameters1(
									to_d2d(l.content), l.mask ? native(*l.mask) : nullptr,
									l.mask_aliased ? D2D1_ANTIALIAS_MODE_ALIASED : D2D1_ANTIALIAS_MODE_PER_PRIMITIVE,
									to_d2d(l.mask_transform), l.opacity, opacity_brush.Get(),
									l.from_background ? D2D1_LAYER_OPTIONS1_INITIALIZE_FROM_BACKGROUND : D2D1_LAYER_OPTIONS1_NONE);
								m_dc->PushLayer(params, nullptr);
								add_clip(l.content);
							}

							void pop_layer() override
							{
								m_dc->PopLayer();
								drop_clip();
							}

							bitmap_ptr create_bitmap(uint32_t width, uint32_t height, const bitmap_options& o, const void* pixels,
							                         uint32_t pitch) override
							{
								D2D1_BITMAP_OPTIONS options = D2D1_BITMAP_OPTIONS_NONE;
								if(o.target) options |= D2D1_BITMAP_OPTIONS_TARGET;
								if(o.cpu_read) options |= D2D1_BITMAP_OPTIONS_CPU_READ;
								if(o.cannot_draw || o.cpu_read) options |= D2D1_BITMAP_OPTIONS_CANNOT_DRAW;

								D2D1_ALPHA_MODE mode = D2D1_ALPHA_MODE_PREMULTIPLIED;
								if(o.mode == alpha::ignore) mode = D2D1_ALPHA_MODE_IGNORE;
								if(o.mode == alpha::straight) mode = D2D1_ALPHA_MODE_STRAIGHT;

								ComPtr<ID2D1Bitmap1> b;
								const D2D1_BITMAP_PROPERTIES1 props =
									D2D1::BitmapProperties1(options, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, mode));
								if(FAILED(m_dc->CreateBitmap(D2D1::SizeU(width, height), pixels, pitch, props, &b))) return nullptr;

								return std::make_shared<d2d_bitmap>(std::move(b));
							}

							bitmap_ptr create_drawn_bitmap(uint32_t width, uint32_t height,
							                               const std::function<void(context&)>& draw) override
							{
								bitmap_options o;
								o.target = true;
								bitmap_ptr out = create_bitmap(width, height, o, nullptr, 0);

								// this context may be drawing: another one of the device draws the bitmap
								if(!out || (!m_inner && !make_inner())) return nullptr;

								std::unique_ptr<d2d_context> inner = std::move(m_inner);
								inner->set_target(out.get());
								inner->begin_draw();
								inner->set_transform({});
								inner->clear({0, 0, 0, 0});
								draw(*inner);

								const bool ok = inner->end_draw();
								inner->set_target(nullptr);
								m_inner = std::move(inner);
								return ok ? out : nullptr;
							}

							effect_ptr create_effect(effect::kind k) override
							{
								static const CLSID ids[] = {CLSID_D2D1GaussianBlur,
								                            CLSID_D2D1Shadow,
								                            CLSID_D2D1ColorMatrix,
								                            CLSID_D2D1Opacity,
								                            CLSID_D2D1Crop,
								                            CLSID_D2D12DAffineTransform,
								                            CLSID_D2D1Blend,
								                            CLSID_D2D1Composite,
								                            CLSID_D2D1AlphaMask,
								                            CLSID_D2D1DirectionalBlur,
								                            CLSID_D2D1TableTransfer,
								                            CLSID_D2D1Morphology,
								                            CLSID_D2D1ArithmeticComposite};

								ComPtr<ID2D1Effect> e;
								if(FAILED(m_dc->CreateEffect(ids[static_cast<int>(k)], &e))) return nullptr;

								auto ret = std::make_shared<d2d_effect>(std::move(e));
								ret->m_kind = k;
								return ret;
							}

							bitmap_ptr create_bitmap(ID3D11Texture2D* texture, const bitmap_options& o) override
							{
								ComPtr<IDXGISurface> surface;
								if(!texture || FAILED(texture->QueryInterface(IID_PPV_ARGS(&surface)))) return nullptr;

								D2D1_BITMAP_OPTIONS options = D2D1_BITMAP_OPTIONS_NONE;
								if(o.target) options |= D2D1_BITMAP_OPTIONS_TARGET;
								if(o.cpu_read) options |= D2D1_BITMAP_OPTIONS_CPU_READ;
								if(o.cannot_draw || o.cpu_read) options |= D2D1_BITMAP_OPTIONS_CANNOT_DRAW;

								D2D1_ALPHA_MODE mode = D2D1_ALPHA_MODE_PREMULTIPLIED;
								if(o.mode == alpha::ignore) mode = D2D1_ALPHA_MODE_IGNORE;
								if(o.mode == alpha::straight) mode = D2D1_ALPHA_MODE_STRAIGHT;

								ComPtr<ID2D1Bitmap1> b;
								const D2D1_BITMAP_PROPERTIES1 props =
									D2D1::BitmapProperties1(options, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, mode));
								if(FAILED(m_dc->CreateBitmapFromDxgiSurface(surface.Get(), &props, &b))) return nullptr;

								return std::make_shared<d2d_bitmap>(std::move(b));
							}

							std::shared_ptr<image> record(const std::function<void(context&)>& draw) override
							{
								ComPtr<ID2D1CommandList> list;
								if(FAILED(m_dc->CreateCommandList(&list))) return nullptr;

								ComPtr<ID2D1Image> before;
								m_dc->GetTarget(&before);
								D2D1_MATRIX_3X2_F transform;
								m_dc->GetTransform(&transform);

								m_dc->SetTarget(list.Get());
								m_dc->BeginDraw();
								m_dc->SetTransform(D2D1::Matrix3x2F::Identity());
								started();
								draw(*this);
								const HRESULT hr = m_dc->EndDraw();
								stopped();

								m_dc->SetTarget(before.Get());
								m_dc->SetTransform(transform);
								if(hr == D2DERR_RECREATE_TARGET) shared::get().device_lost(m_generation);
								if(FAILED(hr) || FAILED(list->Close())) return nullptr;

								return std::make_shared<d2d_recording>(std::move(list));
							}

							ID2D1DeviceContext5* get() const { return m_dc.Get(); }

							// solid paints share one brush, recolored for each draw
							ID2D1Brush* brush_of(const paint& p)
							{
								if(p.kind == paint::solid && p.opacity == 1 && p.transform.identity())
								{
									if(!m_solid)
										m_dc->CreateSolidColorBrush(to_d2d(p.c), &m_solid);
									else
										m_solid->SetColor(to_d2d(p.c));
									return m_solid.Get();
								}

								m_last = brush(*this, p);
								return m_last.Get();
							}

							ID2D1GradientStopCollection* stops_of(const std::vector<gradient_stop>& stops, extend spread)
							{
								const std::string key = stops_key(stops, spread);
								auto it = m_stops.find(key);
								if(it != m_stops.end()) return it->second.Get();

								std::vector<D2D1_GRADIENT_STOP> list;
								list.reserve(stops.size());
								for(const gradient_stop& s : stops)
									list.push_back({s.offset, to_d2d(s.c)});

								ComPtr<ID2D1GradientStopCollection> made;
								if(FAILED(m_dc->CreateGradientStopCollection(list.data(), static_cast<UINT32>(list.size()), D2D1_GAMMA_2_2,
								                                             static_cast<D2D1_EXTEND_MODE>(spread), &made)))
									return nullptr;

								if(m_stops.size() > 256) m_stops.clear();
								m_stops.emplace(key, made);
								return made.Get();
							}

						private:
							ComPtr<ID2D1DeviceContext5> m_dc;
							uint64_t m_generation = 0;
							uint64_t m_batch = 0;
							bool m_drawing = false;
							std::shared_ptr<image_use> m_target;
							// bounds of the clips and layers pushed, each within the one before, in the target's pixels
							std::vector<rect> m_clips;

							// what is drawn from now on belongs to it
							void next_batch()
							{
								static std::atomic<uint64_t> last{0};
								m_batch = ++last;
								if(m_target) m_target->written = m_batch;
							}

							void add_clip(const rect& r)
							{
								rect now = m_clips.empty() ? rect::infinite() : m_clips.back();
								if(r.left > rect::infinite().left) now = intersect(now, transform().bounds(r));
								m_clips.push_back(now);
							}

							void drop_clip()
							{
								if(!m_clips.empty()) m_clips.pop_back();
							}

							// the part of the target that shows; no larger than the clips when the target has no size (a recording)
							rect visible_area() const
							{
								const rect clip = m_clips.empty() ? rect::infinite() : m_clips.back();

								ComPtr<ID2D1Image> target;
								ComPtr<ID2D1Bitmap> bitmap;
								m_dc->GetTarget(&target);
								if(!target || FAILED(target.As(&bitmap))) return clip;

								const D2D1_SIZE_U s = bitmap->GetPixelSize();
								return intersect(clip, {0, 0, static_cast<float>(s.width), static_cast<float>(s.height)});
							}

							bool make_inner()
							{
								ComPtr<ID2D1Device> device;
								m_dc->GetDevice(&device);
								ComPtr<ID2D1DeviceContext> dc;
								if(!device || FAILED(device->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &dc))) return false;

								ComPtr<ID2D1DeviceContext5> dc5;
								if(FAILED(dc.As(&dc5))) return false;

								m_inner = std::make_unique<d2d_context>(std::move(dc5), m_generation);
								return true;
							}

							ComPtr<ID2D1SolidColorBrush> m_solid;
							std::unique_ptr<d2d_context> m_inner;
							ComPtr<ID2D1Brush> m_last;
							std::map<std::string, ComPtr<ID2D1GradientStopCollection>> m_stops;
					};

					void flush_batch(uint64_t batch)
					{
						for(d2d_context* c : t_drawing)
						{
							if(c->batch() == batch) return c->flush();
						}
					}

					// A context for a device context someone else owns.
					class borrowed_context : public d2d_context
					{
						public:
							explicit borrowed_context(ID2D1DeviceContext5* dc) : d2d_context(dc, shared::get().generation_of(dc)) {}
					};

					class d2d_window_surface : public window_surface
					{
						public:
							explicit d2d_window_surface(HWND hwnd) : m_surface(hwnd) {}

							bool prepare(uint32_t width, uint32_t height) override
							{
								const bool ok = m_surface.prepare(width, height);
								if(m_frame && m_frame->get() != m_surface.frame()) m_frame.reset();
								return ok;
							}

							bool complete() const override { return m_surface.complete(); }

							void set_complete() override { m_surface.set_complete(); }

							bitmap_ptr frame() override
							{
								ID2D1Bitmap1* f = m_surface.frame();
								if(!f)
									m_frame.reset();
								else if(!m_frame || m_frame->get() != f)
									m_frame = std::make_shared<d2d_bitmap>(ComPtr<ID2D1Bitmap1>(f));
								return m_frame;
							}

							uint32_t width() const override { return m_surface.width(); }

							uint32_t height() const override { return m_surface.height(); }

							context* begin_draw() override
							{
								context* c = context_of(m_surface.begin_draw());
								if(!c) return nullptr;

								m_context->started();
								frame();
								m_context->target_is(m_frame);
								return c;
							}

							bool end_draw() override
							{
								const bool ok = m_surface.end_draw();
								if(m_context)
								{
									m_context->target_is(nullptr);
									m_context->stopped();
								}
								return ok;
							}

							bool scroll(int dx, int dy) override { return m_surface.scroll(dx, dy); }

							bool present() override { return m_surface.present(); }

							void set_margin_color(const color& c) override { m_surface.set_margin_color(to_d2d(c)); }

							void set_margin(uint32_t px) override { m_surface.set_margin(px); }

							void release() override
							{
								m_frame.reset();
								m_surface.release();
							}

							void set_overlay(std::function<void(context& c, const bitmap_ptr& frame)> fn) override
							{
								if(!fn)
								{
									m_surface.set_overlay(nullptr);
									return;
								}

								m_surface.set_overlay(
									[this, fn = std::move(fn)](ID2D1DeviceContext5* dc, ID2D1Bitmap1* frame)
									{
										context* c = context_of(dc);
										const bitmap_ptr b = std::make_shared<d2d_bitmap>(ComPtr<ID2D1Bitmap1>(frame));
										if(c) fn(*c, b);
									});
							}

						private:
							display::d2d::window_surface m_surface;
							std::shared_ptr<d2d_bitmap> m_frame;
							std::unique_ptr<d2d_context> m_context;

							context* context_of(ID2D1DeviceContext5* dc)
							{
								if(!dc) return nullptr;
								if(!m_context || m_context->get() != dc)
									m_context = std::make_unique<d2d_context>(dc, shared::get().generation_of(dc));
								return m_context.get();
							}
					};

					class d2d_dc_target : public dc_target
					{
						public:
							context* bind(HDC dc, int left, int top, int right, int bottom) override
							{
								if(!m_target)
								{
									const D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
										D2D1_RENDER_TARGET_TYPE_SOFTWARE,
										D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE), 96.f, 96.f);
									ComPtr<ID2D1DeviceContext5> d;
									if(FAILED(shared::get().factory()->CreateDCRenderTarget(&props, &m_target)) || FAILED(m_target.As(&d)))
									{
										m_target.Reset();
										return nullptr;
									}
									m_context = std::make_unique<d2d_context>(std::move(d), 0);
								}

								const RECT area = {left, top, right, bottom};
								if(FAILED(m_target->BindDC(dc, &area))) return nullptr;
								return m_context.get();
							}

						private:
							ComPtr<ID2D1DCRenderTarget> m_target;
							std::unique_ptr<d2d_context> m_context;
					};

					class d2d_device : public device
					{
						public:
							uint64_t generation() const override { return shared::get().generation(); }

							void lost(uint64_t generation) override { shared::get().device_lost(generation); }

							uint32_t max_bitmap_size() override { return shared::get().max_bitmap_size(); }

							bool software() const override { return shared::get().is_warp(); }

							void trim(uint32_t unused_ms) override
							{
								drop_unused(unused_ms);
								shared::get().trim(unused_ms);
							}

							void drop_unused(uint32_t unused_ms) override { trim_shadows(unused_ms); }

							uint64_t adapter_luid() override { return shared::get().adapter_luid(); }

							void gpu_memory(uint64_t& local, uint64_t& non_local) override { shared::get().gpu_memory(local, non_local); }

							context& thread_context() override
							{
								thread_local ID2D1DeviceContext5* raw = nullptr;
								thread_local std::unique_ptr<d2d_context> wrapped;

								ID2D1DeviceContext5* dc = shared::get().thread_context();
								if(!wrapped || dc != raw)
								{
									raw = dc;
									wrapped = std::make_unique<d2d_context>(dc, shared::get().generation_of(dc));
								}
								return *wrapped;
							}

							std::unique_ptr<context> new_context() override
							{
								uint64_t generation = 0;
								ComPtr<ID2D1DeviceContext5> dc = shared::get().new_context(&generation);
								if(!dc) return nullptr;

								return std::make_unique<d2d_context>(std::move(dc), generation);
							}

							bool paint_pixels(uint32_t* pixels, int width, int height, const std::function<void(context&)>& draw) override
							{
								return shared::get().paint_pixels(pixels, width, height,
								                                  [&](ID2D1DeviceContext5* dc)
								                                  {
																	  d2d_context c(dc, 0);
																	  c.started();
																	  draw(c);
																  });
							}

							std::unique_ptr<window_surface> create_window_surface(HWND hwnd) override
							{
								return std::make_unique<d2d_window_surface>(hwnd);
							}

							std::unique_ptr<dc_target> create_dc_target() override { return std::make_unique<d2d_dc_target>(); }
					};

					// null for another backend's contexts
					d2d_context* d2d_of(context& c)
					{
						return dynamic_cast<d2d_context*>(&c);
					}

				} // namespace

				ID2D1DeviceContext5* native(context& c)
				{
					d2d_context* d = d2d_of(c);
					return d ? d->get() : nullptr;
				}

				ID2D1Image* native(image& i)
				{
					if(auto* b = dynamic_cast<d2d_bitmap*>(&i)) return b->get();
					if(auto* r = dynamic_cast<d2d_recording*>(&i)) return r->get();
					if(auto* e = dynamic_cast<d2d_effect*>(&i))
					{
						ID2D1Image* out = nullptr;
						e->get()->GetOutput(&out);
						// the effect holds its output
						if(out) out->Release();
						return out;
					}
					return nullptr;
				}

				ID2D1Bitmap1* native(bitmap& b)
				{
					auto* d = dynamic_cast<d2d_bitmap*>(&b);
					return d ? d->get() : nullptr;
				}

				ID2D1Effect* native(effect& e)
				{
					auto* d = dynamic_cast<d2d_effect*>(&e);
					return d ? d->get() : nullptr;
				}

				ID2D1Geometry* native(const path& p)
				{
					path::data& d = p.shape_for_backend();
					std::lock_guard<std::mutex> guard(d.lock);
					if(!d.made)
					{
						ComPtr<ID2D1Geometry> g = make_geometry(d);
						if(!g) return nullptr;
						d.made = hold(g.Detach());
					}
					return static_cast<ID2D1Geometry*>(d.made.get());
				}

				ComPtr<ID2D1Brush> brush(context& c, const paint& p)
				{
					d2d_context* of = d2d_of(c);
					if(!of) return nullptr;

					d2d_context& dc = *of;
					ID2D1DeviceContext5* d = dc.get();
					const D2D1_BRUSH_PROPERTIES props = D2D1::BrushProperties(p.opacity, to_d2d(p.transform));
					ComPtr<ID2D1Brush> ret;

					switch(p.kind)
					{
					case paint::solid:
					{
						ComPtr<ID2D1SolidColorBrush> b;
						d->CreateSolidColorBrush(to_d2d(p.c), props, &b);
						ret = b;
						break;
					}
					case paint::linear:
					{
						ID2D1GradientStopCollection* stops = dc.stops_of(p.stops, p.spread);
						ComPtr<ID2D1LinearGradientBrush> b;
						if(stops)
							d->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(to_d2d(p.start), to_d2d(p.end)), props, stops,
							                             &b);
						ret = b;
						break;
					}
					case paint::radial:
					{
						ID2D1GradientStopCollection* stops = dc.stops_of(p.stops, p.spread);
						ComPtr<ID2D1RadialGradientBrush> b;
						if(stops)
							d->CreateRadialGradientBrush(
								D2D1::RadialGradientBrushProperties(to_d2d(p.center), to_d2d(p.origin_offset), p.rx, p.ry), props, stops,
								&b);
						ret = b;
						break;
					}
					case paint::pattern:
					{
						ComPtr<ID2D1BitmapBrush1> b;
						if(p.pattern_bitmap) dc.reading(*p.pattern_bitmap);
						if(p.pattern_bitmap)
							d->CreateBitmapBrush(native(*p.pattern_bitmap),
							                     D2D1::BitmapBrushProperties1(static_cast<D2D1_EXTEND_MODE>(p.extend_x),
							                                                  static_cast<D2D1_EXTEND_MODE>(p.extend_y),
							                                                  static_cast<D2D1_INTERPOLATION_MODE>(p.filter)),
							                     props, &b);
						ret = b;
						break;
					}
					}

					return ret;
				}

				ComPtr<ID2D1StrokeStyle1> stroke_style(const stroke& s)
				{
					ComPtr<ID2D1StrokeStyle1> ret;
					ID2D1Factory5* f = shared::get().factory();
					if(!f) return ret;

					// styles belong to the factory; strokes repeat the same few
					static std::mutex lock;
					static std::map<std::string, ComPtr<ID2D1StrokeStyle1>> made;
					std::string key;
					for(float v : {static_cast<float>(s.start), static_cast<float>(s.end), static_cast<float>(s.dash_cap),
					               static_cast<float>(s.line_join), s.miter_limit, s.dash_offset, s.hairline ? 1.0f : 0.0f})
						key.append(reinterpret_cast<const char*>(&v), sizeof(v));
					key.append(reinterpret_cast<const char*>(s.dashes.data()), s.dashes.size() * sizeof(float));
					std::lock_guard<std::mutex> guard(lock);
					auto it = made.find(key);
					if(it != made.end()) return it->second;

					const D2D1_STROKE_STYLE_PROPERTIES1 props = D2D1::StrokeStyleProperties1(
						static_cast<D2D1_CAP_STYLE>(s.start), static_cast<D2D1_CAP_STYLE>(s.end), static_cast<D2D1_CAP_STYLE>(s.dash_cap),
						static_cast<D2D1_LINE_JOIN>(s.line_join), s.miter_limit,
						s.dashes.empty() ? D2D1_DASH_STYLE_SOLID : D2D1_DASH_STYLE_CUSTOM, s.dash_offset,
						s.hairline ? D2D1_STROKE_TRANSFORM_TYPE_HAIRLINE : D2D1_STROKE_TRANSFORM_TYPE_NORMAL);
					f->CreateStrokeStyle(props, s.dashes.empty() ? nullptr : s.dashes.data(), static_cast<UINT32>(s.dashes.size()), &ret);
					if(made.size() > 256) made.clear();
					if(ret) made.emplace(std::move(key), ret);
					return ret;
				}

				bitmap_ptr wrap(ComPtr<ID2D1Bitmap1> b)
				{
					if(!b) return nullptr;
					return std::make_shared<d2d_bitmap>(std::move(b));
				}

				effect_ptr wrap(ComPtr<ID2D1Effect> e)
				{
					if(!e) return nullptr;
					return std::make_shared<d2d_effect>(std::move(e));
				}

				path wrap(ComPtr<ID2D1Geometry> g)
				{
					path p;
					path::data& d = p.shape_for_backend();
					d.type = path::kind::native;
					if(g) d.made = hold(g.Detach());
					return p;
				}

				std::unique_ptr<context> wrap(ID2D1DeviceContext5* dc)
				{
					if(!dc) return nullptr;
					return std::make_unique<borrowed_context>(dc);
				}

				device& backend_device()
				{
					static d2d_device d;
					return d;
				}
			} // namespace d2d

			device& device::get()
			{
				static device& d = []() -> device&
				{
					const char* v = std::getenv("YURBA_DRAW");
					if(v && (std::string(v) == "gpu" || std::string(v) == "dx11")) return gpu_backend::backend_device();
					if(v && std::string(v) == "dx12") return gpu_backend::backend_device(display::gpu::api::d3d12);
					if(v && std::string(v) == "vulkan") return gpu_backend::backend_device(display::gpu::api::vulkan);
					if(v && std::string(v) == "cpu") return cpu::backend_device();
					return d2d::backend_device();
				}();

				device* hosted = gpu_backend::hosted_device(d2d::shared::get().generation());
				return hosted ? *hosted : d;
			}

			bool device::use_device(display::gpu::device* host)
			{
				return gpu_backend::use_device(host);
			}

			bool device::hosted()
			{
				return gpu_backend::hosted_device(d2d::shared::get().generation()) != nullptr;
			}

			void device::prefer_adapter(uint64_t luid)
			{
				d2d::shared::get().prefer_adapter(luid);
			}

			IDWriteFactory5* dwrite_factory()
			{
				return d2d::shared::get().dwrite();
			}

			// Direct2D's own math, so the results match its to the bit
			matrix matrix::rotation(float degrees, point center)
			{
				D2D1_MATRIX_3X2_F m;
				D2D1MakeRotateMatrix(degrees, d2d::to_d2d(center), &m);
				return d2d::from_d2d(m);
			}

			bool matrix::invert()
			{
				D2D1_MATRIX_3X2_F m = d2d::to_d2d(*this);
				if(!D2D1InvertMatrix(&m)) return false;

				*this = d2d::from_d2d(m);
				return true;
			}

			bitmap_ptr video_bitmap(context& c, video_source& source)
			{
				const uint64_t generation = c.generation();
				video_frame f = source.current_frame();
				if(!f.texture || !generation || f.generation != generation) return nullptr;

				// another backend wraps the texture itself, which costs nothing to make
				bitmap_options o;
				o.mode = alpha::ignore;
				if(!d2d::native(c)) return c.create_bitmap(f.texture.Get(), o);

				d2d::ComPtr<ID2D1Bitmap1> made;
				if(f.view && SUCCEEDED(f.view.As(&made))) return d2d::wrap(made);

				bitmap_ptr b = c.create_bitmap(f.texture.Get(), o);
				auto* d = dynamic_cast<d2d::d2d_bitmap*>(b.get());
				if(!d) return nullptr;

				source.keep_view(f.texture.Get(), d->get());
				return b;
			}

			void draw_video(context& c, video_source& source, const rect& dst)
			{
				bitmap_ptr b = video_bitmap(c, source);
				if(!b) return;

				const matrix m = c.transform();
				source.drawn_at((dst.right - dst.left) * std::hypot(m.m11, m.m12), (dst.bottom - dst.top) * std::hypot(m.m21, m.m22));
				c.draw_bitmap(*b, dst, 1, interpolation::linear);
			}

			device_lock::device_lock()
			{
				ID2D1Multithread* m = nullptr;
				if(ID2D1Factory5* f = d2d::shared::get().factory()) f->QueryInterface(IID_PPV_ARGS(&m));
				if(m) m->Enter();
				m_lock = m;
			}

			device_lock::~device_lock()
			{
				if(auto* m = static_cast<ID2D1Multithread*>(m_lock))
				{
					m->Leave();
					m->Release();
				}
			}

			static_assert(sizeof(glyph_offset) == sizeof(DWRITE_GLYPH_OFFSET));

			std::optional<path> glyph_outline(const glyph_run& run, point origin)
			{
				ID2D1Factory5* factory = d2d::shared::get().factory();
				if(!factory || !run.face || !run.count) return std::nullopt;

				d2d::ComPtr<ID2D1PathGeometry1> made;
				d2d::ComPtr<ID2D1GeometrySink> sink;
				if(FAILED(factory->CreatePathGeometry(&made)) || FAILED(made->Open(&sink))) return std::nullopt;

				sink->SetFillMode(D2D1_FILL_MODE_WINDING);
				const HRESULT hr = run.face->GetGlyphRunOutline(run.em, run.glyphs, run.advances,
				                                                reinterpret_cast<const DWRITE_GLYPH_OFFSET*>(run.offsets), run.count, FALSE,
				                                                (run.bidi_level & 1) != 0, sink.Get());
				if(FAILED(sink->Close()) || FAILED(hr)) return std::nullopt;

				return d2d::wrap(d2d::ComPtr<ID2D1Geometry>(made)).transformed(matrix::translation(origin.x, origin.y));
			}

			rect path::bounds(const matrix& m, float stroke_width, const stroke* style) const
			{
				ID2D1Geometry* g = d2d::native(*this);
				D2D1_RECT_F r = {};
				if(!g) return {};

				const D2D1_MATRIX_3X2_F t = d2d::to_d2d(m);
				if(stroke_width > 0)
					g->GetWidenedBounds(stroke_width, style ? d2d::stroke_style(*style).Get() : nullptr, &t, &r);
				else
					g->GetBounds(&t, &r);
				return d2d::from_d2d(r);
			}

			bool path::fill_contains(point p, const matrix& m) const
			{
				ID2D1Geometry* g = d2d::native(*this);
				BOOL hit = FALSE;
				const D2D1_MATRIX_3X2_F t = d2d::to_d2d(m);
				if(g) g->FillContainsPoint(d2d::to_d2d(p), &t, D2D1_DEFAULT_FLATTENING_TOLERANCE, &hit);
				return hit;
			}

			bool path::stroke_contains(point p, float width, const stroke* style, const matrix& m) const
			{
				ID2D1Geometry* g = d2d::native(*this);
				BOOL hit = FALSE;
				const D2D1_MATRIX_3X2_F t = d2d::to_d2d(m);
				if(g)
					g->StrokeContainsPoint(d2d::to_d2d(p), width, style ? d2d::stroke_style(*style).Get() : nullptr, &t,
					                       D2D1_DEFAULT_FLATTENING_TOLERANCE, &hit);
				return hit;
			}
		} // namespace draw
	} // namespace display
} // namespace yurba
