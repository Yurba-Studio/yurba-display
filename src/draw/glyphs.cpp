#include "glyphs.h"
#include "d2d/shared.h"

#include <algorithm>
#include <cmath>

namespace yurba
{
	namespace display
	{
		namespace draw
		{
			namespace
			{
				using Microsoft::WRL::ComPtr;

				// Hands a layout's runs and lines to callbacks.
				class run_renderer : public IDWriteTextRenderer
				{
					public:
						run_renderer(const std::function<void(const glyph_run&, point)>& glyphs,
						             const std::function<void(const rect&)>& fill)
							: m_glyphs(glyphs), m_fill(fill)
						{
						}

						STDMETHODIMP QueryInterface(REFIID id, void** out) override
						{
							if(id == __uuidof(IUnknown) || id == __uuidof(IDWritePixelSnapping) || id == __uuidof(IDWriteTextRenderer))
							{
								*out = static_cast<IDWriteTextRenderer*>(this);
								return S_OK;
							}

							*out = nullptr;
							return E_NOINTERFACE;
						}

						// lives on the stack, never freed through COM
						STDMETHODIMP_(ULONG) AddRef() override { return 1; }

						STDMETHODIMP_(ULONG) Release() override { return 1; }

						STDMETHODIMP IsPixelSnappingDisabled(void*, BOOL* disabled) override
						{
							*disabled = FALSE;
							return S_OK;
						}

						STDMETHODIMP GetCurrentTransform(void*, DWRITE_MATRIX* m) override
						{
							*m = {1, 0, 0, 1, 0, 0};
							return S_OK;
						}

						STDMETHODIMP GetPixelsPerDip(void*, FLOAT* ppd) override
						{
							*ppd = 1;
							return S_OK;
						}

						STDMETHODIMP DrawGlyphRun(void*, FLOAT x, FLOAT y, DWRITE_MEASURING_MODE, const DWRITE_GLYPH_RUN* gr,
						                          const DWRITE_GLYPH_RUN_DESCRIPTION*, IUnknown*) override
						{
							glyph_run run;
							run.face = gr->fontFace;
							run.em = gr->fontEmSize;
							run.bidi_level = static_cast<uint8_t>(gr->bidiLevel);
							run.count = gr->glyphCount;
							run.glyphs = gr->glyphIndices;
							run.advances = gr->glyphAdvances;
							run.offsets = reinterpret_cast<const glyph_offset*>(gr->glyphOffsets);

							ComPtr<IDWriteFontFace2> face2;
							if(SUCCEEDED(gr->fontFace->QueryInterface(IID_PPV_ARGS(&face2)))) run.color = face2->IsColorFont() != FALSE;

							m_glyphs(run, {x, y});
							return S_OK;
						}

						STDMETHODIMP DrawUnderline(void*, FLOAT x, FLOAT y, const DWRITE_UNDERLINE* u, IUnknown*) override
						{
							m_fill({x, y + u->offset, x + u->width, y + u->offset + u->thickness});
							return S_OK;
						}

						STDMETHODIMP DrawStrikethrough(void*, FLOAT x, FLOAT y, const DWRITE_STRIKETHROUGH* s, IUnknown*) override
						{
							m_fill({x, y + s->offset, x + s->width, y + s->offset + s->thickness});
							return S_OK;
						}

						STDMETHODIMP DrawInlineObject(void*, FLOAT, FLOAT, IDWriteInlineObject*, BOOL, BOOL, IUnknown*) override
						{
							return S_OK;
						}

					private:
						const std::function<void(const glyph_run&, point)>& m_glyphs;
						const std::function<void(const rect&)>& m_fill;
				};

				IDWriteRenderingParams* system_params()
				{
					static const ComPtr<IDWriteRenderingParams> p = []
					{
						ComPtr<IDWriteRenderingParams> made;
						dwrite_factory()->CreateRenderingParams(&made);
						return made;
					}();

					return p.Get();
				}
			} // namespace

			namespace
			{
				// the mode Direct2D picks for the face and size
				DWRITE_RENDERING_MODE1 rendering_of(IDWriteFontFace* face, float em, const DWRITE_MATRIX& t, DWRITE_GRID_FIT_MODE& grid)
				{
					DWRITE_RENDERING_MODE1 rendering = DWRITE_RENDERING_MODE1_NATURAL_SYMMETRIC;

					ComPtr<IDWriteFontFace3> face3;
					if(face && SUCCEEDED(face->QueryInterface(IID_PPV_ARGS(&face3))))
						face3->GetRecommendedRenderingMode(em, 96, 96, &t, FALSE, DWRITE_OUTLINE_THRESHOLD_ANTIALIASED,
						                                   DWRITE_MEASURING_MODE_NATURAL, system_params(), &rendering, &grid);

					// an analysis has no outline mode; large text is filled from its outline before it gets here
					return rendering == DWRITE_RENDERING_MODE1_OUTLINE ? DWRITE_RENDERING_MODE1_NATURAL_SYMMETRIC : rendering;
				}
			} // namespace

			glyph_grid glyph_grid_of(text_antialias mode, IDWriteFontFace* face, float em, float sx, float sy)
			{
				if(mode == text_antialias::aliased) return {};

				DWRITE_GRID_FIT_MODE fit = DWRITE_GRID_FIT_MODE_DEFAULT;
				const bool symmetric = rendering_of(face, em, {sx, 0, 0, sy, 0, 0}, fit) == DWRITE_RENDERING_MODE1_NATURAL_SYMMETRIC;
				if(mode == text_antialias::cleartype) return {6, symmetric ? 5 : 1};

				return symmetric ? glyph_grid{4, 4} : glyph_grid{8, 1};
			}

			glyph_spot spot_of(const glyph_grid& grid, point at)
			{
				auto place = [](float v, int steps, int& whole, uint8_t& phase)
				{
					const long q = std::lround(v * steps);
					whole = static_cast<int>(std::floor(static_cast<double>(q) / steps));
					phase = static_cast<uint8_t>((q - static_cast<long>(whole) * steps) * (k_phase_units / steps));
				};

				glyph_spot s;

				place(at.x, grid.x, s.x, s.phase_x);
				place(at.y, grid.y, s.y, s.phase_y);
				return s;
			}

			bool glyph_coverage(const glyph_run& run, point origin, const matrix& m, text_antialias mode, glyph_mask& out,
			                    const raster::area* clip)
			{
				out.width = 0;
				out.height = 0;
				out.alpha.clear();
				if(!run.count) return true;

				DWRITE_GLYPH_RUN gr{};
				gr.fontFace = run.face;
				gr.fontEmSize = run.em;
				gr.glyphCount = run.count;
				gr.glyphIndices = run.glyphs;
				gr.glyphAdvances = run.advances;
				gr.glyphOffsets = reinterpret_cast<const DWRITE_GLYPH_OFFSET*>(run.offsets);
				gr.bidiLevel = run.bidi_level;

				const DWRITE_MATRIX t = {m.m11, m.m12, m.m21, m.m22, m.dx, m.dy};
				const bool aliased = mode == text_antialias::aliased;
				const bool cleartype = mode == text_antialias::cleartype;
				const DWRITE_TEXT_ANTIALIAS_MODE antialias =
					cleartype ? DWRITE_TEXT_ANTIALIAS_MODE_CLEARTYPE : DWRITE_TEXT_ANTIALIAS_MODE_GRAYSCALE;

				DWRITE_GRID_FIT_MODE grid = DWRITE_GRID_FIT_MODE_DEFAULT;
				const DWRITE_RENDERING_MODE1 rendering = aliased ? DWRITE_RENDERING_MODE1_ALIASED : rendering_of(run.face, run.em, t, grid);

				ComPtr<IDWriteGlyphRunAnalysis> analysis;
				if(FAILED(dwrite_factory()->CreateGlyphRunAnalysis(&gr, &t, rendering, DWRITE_MEASURING_MODE_NATURAL, grid, antialias,
				                                                   origin.x, origin.y, &analysis)))
					return false;

				// aliased rendering has only the aliased texture; grayscale antialiasing fills it with coverage
				const DWRITE_TEXTURE_TYPE type = cleartype && !aliased ? DWRITE_TEXTURE_CLEARTYPE_3x1 : DWRITE_TEXTURE_ALIASED_1x1;

				RECT bounds{};
				if(FAILED(analysis->GetAlphaTextureBounds(type, &bounds))) return false;

				if(clip)
				{
					bounds.left = std::max<LONG>(bounds.left, clip->left);
					bounds.top = std::max<LONG>(bounds.top, clip->top);
					bounds.right = std::min<LONG>(bounds.right, clip->right);
					bounds.bottom = std::min<LONG>(bounds.bottom, clip->bottom);
				}

				if(bounds.right <= bounds.left || bounds.bottom <= bounds.top) return true;

				out.x = bounds.left;
				out.y = bounds.top;
				out.width = bounds.right - bounds.left;
				out.height = bounds.bottom - bounds.top;
				out.cleartype = type == DWRITE_TEXTURE_CLEARTYPE_3x1;
				out.alpha.resize(size_t(out.width) * out.height * (out.cleartype ? 3 : 1));

				return SUCCEEDED(analysis->CreateAlphaTexture(type, &bounds, out.alpha.data(), static_cast<UINT32>(out.alpha.size())));
			}

			bool color_layers(const glyph_run& run, point origin, const std::function<void(const glyph_run&, point, const color*)>& layer)
			{
				ComPtr<IDWriteFactory4> f4;
				if(FAILED(dwrite_factory()->QueryInterface(IID_PPV_ARGS(&f4)))) return false;

				DWRITE_GLYPH_RUN gr{};
				gr.fontFace = run.face;
				gr.fontEmSize = run.em;
				gr.glyphCount = run.count;
				gr.glyphIndices = run.glyphs;
				gr.glyphAdvances = run.advances;
				gr.glyphOffsets = reinterpret_cast<const DWRITE_GLYPH_OFFSET*>(run.offsets);
				gr.bidiLevel = run.bidi_level;

				ComPtr<IDWriteColorGlyphRunEnumerator1> layers;
				const HRESULT hr = f4->TranslateColorGlyphRun({origin.x, origin.y}, &gr, nullptr, DWRITE_GLYPH_IMAGE_FORMATS_COLR,
				                                              DWRITE_MEASURING_MODE_NATURAL, nullptr, 0, &layers);
				if(FAILED(hr)) return false;

				BOOL more = FALSE;
				while(SUCCEEDED(layers->MoveNext(&more)) && more)
				{
					const DWRITE_COLOR_GLYPH_RUN1* l = nullptr;
					if(FAILED(layers->GetCurrentRun(&l))) break;

					glyph_run part = run;
					part.color = false;
					part.count = l->glyphRun.glyphCount;
					part.glyphs = l->glyphRun.glyphIndices;
					part.advances = l->glyphRun.glyphAdvances;
					part.offsets = reinterpret_cast<const glyph_offset*>(l->glyphRun.glyphOffsets);

					// palette index 0xffff: the text's own colour
					const color own = {l->runColor.r, l->runColor.g, l->runColor.b, l->runColor.a};
					layer(part, {l->baselineOriginX, l->baselineOriginY}, l->paletteIndex == 0xffff ? nullptr : &own);
				}

				return true;
			}

			void layout_runs(IDWriteTextLayout* layout, point origin, const std::function<void(const glyph_run&, point)>& glyphs,
			                 const std::function<void(const rect&)>& fill)
			{
				run_renderer r(glyphs, fill);
				layout->Draw(nullptr, &r, origin.x, origin.y);
			}
		} // namespace draw
	} // namespace display
} // namespace yurba
