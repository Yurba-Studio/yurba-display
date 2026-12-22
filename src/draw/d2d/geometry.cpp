#include "native.h"

#include <map>
#include <mutex>
#include <string>
#include <vector>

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
				} // namespace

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

				path wrap(ComPtr<ID2D1Geometry> g)
				{
					path p;
					path::data& d = p.shape_for_backend();
					d.type = path::kind::native;
					if(g) d.made = hold(g.Detach());
					return p;
				}
			} // namespace d2d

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
