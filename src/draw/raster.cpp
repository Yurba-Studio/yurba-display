#include "raster.h"
#include "d2d/native.h"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace yurba
{
	namespace display
	{
		namespace draw
		{
			namespace raster
			{
				namespace
				{
					// device pixels a flattened curve may stray from the true one
					constexpr float k_tolerance = 0.1f;

					// how far from the target a point can be: past it the coverage's arithmetic overflows
					constexpr float k_far = 1e9f;

					// NaN ends up far away too
					point within_reach(point p)
					{
						const auto limited = [](float v)
						{
							return v > -k_far ? std::min(v, k_far) : -k_far;
						};

						return {limited(p.x), limited(p.y)};
					}

					float scale_of(const matrix& m)
					{
						return std::sqrt(std::abs(m.m11 * m.m22 - m.m12 * m.m21));
					}

					// Turns figures into lines in device space; figures are closed, as a fill closes them.
					class flattener
					{
						public:
							flattener(const matrix& m, std::vector<line>& out) : m_m(m), m_out(out) {}

							void begin(point p)
							{
								close();

								m_start = within_reach(m_m.apply(p));
								m_at = m_start;
								m_open = true;
							}

							void line_to(point p) { to(m_m.apply(p)); }

							void cubic_to(point c1, point c2, point end)
							{
								const point p0 = m_at;
								const point p1 = m_m.apply(c1);
								const point p2 = m_m.apply(c2);
								const point p3 = m_m.apply(end);

								// Wang's formula: enough segments for the tolerance, from the second differences
								const float ax = p0.x - 2 * p1.x + p2.x;
								const float ay = p0.y - 2 * p1.y + p2.y;
								const float bx = p1.x - 2 * p2.x + p3.x;
								const float by = p1.y - 2 * p2.y + p3.y;
								const float dd = std::sqrt(std::max(ax * ax + ay * ay, bx * bx + by * by));
								const int n = std::clamp(static_cast<int>(std::ceil(std::sqrt(0.75f * dd / k_tolerance))), 1, 1000);

								for(int i = 1; i <= n; ++i)
								{
									const float t = static_cast<float>(i) / n;
									const float u = 1 - t;

									const float a = u * u * u;
									const float b = 3 * u * u * t;
									const float c = 3 * u * t * t;
									const float d = t * t * t;

									to({a * p0.x + b * p1.x + c * p2.x + d * p3.x, a * p0.y + b * p1.y + c * p2.y + d * p3.y});
								}
							}

							// an SVG arc, in the shape's own space
							void arc_to(point from, point end, size radii, float rotation, bool clockwise, bool large)
							{
								float rx = std::abs(radii.width);
								float ry = std::abs(radii.height);
								if(rx <= 0 || ry <= 0 || (from.x == end.x && from.y == end.y))
								{
									line_to(end);
									return;
								}

								// the centre from the end points, SVG 1.1 F.6.5
								const float phi = rotation * std::numbers::pi_v<float> / 180;
								const float cs = std::cos(phi);
								const float sn = std::sin(phi);

								const float hx = (from.x - end.x) / 2;
								const float hy = (from.y - end.y) / 2;
								const float x1 = cs * hx + sn * hy;
								const float y1 = -sn * hx + cs * hy;

								const float lambda = x1 * x1 / (rx * rx) + y1 * y1 / (ry * ry);
								if(lambda > 1)
								{
									rx *= std::sqrt(lambda);
									ry *= std::sqrt(lambda);
								}

								const float num = rx * rx * ry * ry - rx * rx * y1 * y1 - ry * ry * x1 * x1;
								const float den = rx * rx * y1 * y1 + ry * ry * x1 * x1;
								float k = den > 0 ? std::sqrt(std::max(0.0f, num / den)) : 0;
								if(large == clockwise) k = -k;

								const float cx1 = k * rx * y1 / ry;
								const float cy1 = -k * ry * x1 / rx;
								const float cx = cs * cx1 - sn * cy1 + (from.x + end.x) / 2;
								const float cy = sn * cx1 + cs * cy1 + (from.y + end.y) / 2;

								const float two_pi = 2 * std::numbers::pi_v<float>;
								const float a0 = std::atan2((y1 - cy1) / ry, (x1 - cx1) / rx);
								float da = std::atan2((-y1 - cy1) / ry, (-x1 - cx1) / rx) - a0;
								if(clockwise && da < 0) da += two_pi;
								if(!clockwise && da > 0) da -= two_pi;

								// steps short enough for the chord to stay within the tolerance at the device size
								const float r = std::max(rx, ry) * std::max(scale_of(m_m), 1e-6f);
								const float step = r > k_tolerance ? 2 * std::acos(std::max(-1.0f, 1 - k_tolerance / r)) : two_pi;
								const int n = std::clamp(static_cast<int>(std::ceil(std::abs(da) / std::max(step, 1e-3f))), 1, 2000);

								for(int i = 1; i < n; ++i)
								{
									const float a = a0 + da * i / n;
									const float ex = rx * std::cos(a);
									const float ey = ry * std::sin(a);

									line_to({cs * ex - sn * ey + cx, sn * ex + cs * ey + cy});
								}

								line_to(end);
							}

							void close()
							{
								if(m_open) to(m_start);

								m_open = false;
							}

						private:
							void to(point p)
							{
								p = within_reach(p);

								// a level line adds nothing to any row
								if(p.y != m_at.y) m_out.push_back({m_at.x, m_at.y, p.x, p.y});

								m_at = p;
							}

							matrix m_m;
							std::vector<line>& m_out;
							point m_start;
							point m_at;
							bool m_open = false;
					};

					// What Direct2D hands over, as lines.
					class sink : public ID2D1SimplifiedGeometrySink
					{
						public:
							sink(const matrix& m, std::vector<line>& out) : m_f(m, out) {}

							STDMETHODIMP QueryInterface(REFIID id, void** out) override
							{
								if(id == __uuidof(IUnknown) || id == __uuidof(ID2D1SimplifiedGeometrySink))
								{
									*out = static_cast<ID2D1SimplifiedGeometrySink*>(this);
									return S_OK;
								}

								*out = nullptr;
								return E_NOINTERFACE;
							}

							// lives on the stack, never freed through COM
							STDMETHODIMP_(ULONG) AddRef() override { return 1; }

							STDMETHODIMP_(ULONG) Release() override { return 1; }

							STDMETHODIMP_(void) SetFillMode(D2D1_FILL_MODE mode) override
							{
								rule = mode == D2D1_FILL_MODE_ALTERNATE ? fill_rule::even_odd : fill_rule::nonzero;
							}

							STDMETHODIMP_(void) SetSegmentFlags(D2D1_PATH_SEGMENT) override {}

							STDMETHODIMP_(void) BeginFigure(D2D1_POINT_2F p, D2D1_FIGURE_BEGIN) override { m_f.begin({p.x, p.y}); }

							STDMETHODIMP_(void) AddLines(const D2D1_POINT_2F* points, UINT32 count) override
							{
								for(UINT32 i = 0; i < count; ++i)
									m_f.line_to({points[i].x, points[i].y});
							}

							STDMETHODIMP_(void) AddBeziers(const D2D1_BEZIER_SEGMENT* b, UINT32 count) override
							{
								for(UINT32 i = 0; i < count; ++i)
									m_f.cubic_to({b[i].point1.x, b[i].point1.y}, {b[i].point2.x, b[i].point2.y},
									             {b[i].point3.x, b[i].point3.y});
							}

							STDMETHODIMP_(void) EndFigure(D2D1_FIGURE_END) override { m_f.close(); }

							STDMETHODIMP Close() override { return S_OK; }

							fill_rule rule = fill_rule::nonzero;

						private:
							flattener m_f;
					};

					void add_figures(const std::vector<path::figure>& figures, flattener& f)
					{
						for(const path::figure& fig : figures)
						{
							f.begin(fig.start);

							point at = fig.start;
							for(const path::segment& s : fig.segments)
							{
								switch(s.kind)
								{
								case path::segment::cubic:
									f.cubic_to(s.p[0], s.p[1], s.p[2]);
									at = s.p[2];
									break;
								case path::segment::arc:
									f.arc_to(at, s.p[0], s.radii, s.rotation, s.clockwise, s.large);
									at = s.p[0];
									break;
								default:
									f.line_to(s.p[0]);
									at = s.p[0];
									break;
								}
							}

							f.close();
						}
					}

					void add_rounded_rect(const rect& b, float rx, float ry, flattener& f)
					{
						rx = std::min(rx, (b.right - b.left) / 2);
						ry = std::min(ry, (b.bottom - b.top) / 2);
						const size r = {rx, ry};

						f.begin({b.left + rx, b.top});
						f.line_to({b.right - rx, b.top});
						f.arc_to({b.right - rx, b.top}, {b.right, b.top + ry}, r, 0, true, false);
						f.line_to({b.right, b.bottom - ry});
						f.arc_to({b.right, b.bottom - ry}, {b.right - rx, b.bottom}, r, 0, true, false);
						f.line_to({b.left + rx, b.bottom});
						f.arc_to({b.left + rx, b.bottom}, {b.left, b.bottom - ry}, r, 0, true, false);
						f.line_to({b.left, b.top + ry});
						f.arc_to({b.left, b.top + ry}, {b.left + rx, b.top}, r, 0, true, false);
						f.close();
					}

					// false for shapes only Direct2D takes apart
					bool add(const path& p, const matrix& m, std::vector<line>& out)
					{
						const path::data& d = p.shape();
						flattener f(m, out);

						switch(d.type)
						{
						case path::kind::figures:
							add_figures(d.figures, f);
							return true;
						case path::kind::rect:
							f.begin({d.box.left, d.box.top});
							f.line_to({d.box.right, d.box.top});
							f.line_to({d.box.right, d.box.bottom});
							f.line_to({d.box.left, d.box.bottom});
							f.close();
							return true;
						case path::kind::ellipse:
						{
							const point right = {d.center.x + d.rx, d.center.y};
							const point left = {d.center.x - d.rx, d.center.y};

							f.begin(right);
							f.arc_to(right, left, {d.rx, d.ry}, 0, true, false);
							f.arc_to(left, right, {d.rx, d.ry}, 0, true, false);
							f.close();
							return true;
						}
						case path::kind::rounded_rect:
							add_rounded_rect(d.box, d.rx, d.ry, f);
							return true;
						case path::kind::group:
							for(const path& part : d.parts)
								if(!add(part, m, out)) return false;
							return true;
						case path::kind::transformed:
							return !d.parts.empty() && add(d.parts[0], d.transform * m, out);
						default:
							return false;
						}
					}

					bool add_native(const path& p, const matrix& m, std::vector<line>& out, fill_rule& rule)
					{
						ID2D1Geometry* g = d2d::native(p);
						if(!g) return false;

						sink k(m, out);
						k.rule = rule;

						const float tolerance = k_tolerance / std::max(scale_of(m), 1e-3f);
						if(FAILED(g->Simplify(D2D1_GEOMETRY_SIMPLIFICATION_OPTION_CUBICS_AND_LINES, nullptr, tolerance, &k))) return false;

						rule = k.rule;
						return true;
					}
				} // namespace

				bool flatten(const path& p, const matrix& m, std::vector<line>& out, fill_rule& rule)
				{
					// a transformed shape fills by its own rule
					const path* own = &p;
					while(own->shape().type == path::kind::transformed && !own->shape().parts.empty())
						own = &own->shape().parts[0];

					rule = own->shape().rule;

					const size_t before = out.size();
					if(add(p, m, out)) return true;

					out.resize(before);
					return add_native(p, m, out, rule);
				}

				bool widen(const path& p, const matrix& m, float width, const stroke* style, std::vector<line>& out, fill_rule& rule)
				{
					if(style && style->hairline) return false;

					ID2D1Geometry* g = d2d::native(p);
					if(!g) return false;

					Microsoft::WRL::ComPtr<ID2D1StrokeStyle1> s = style ? d2d::stroke_style(*style) : nullptr;

					// widened in the shape's space, as Direct2D strokes it, then taken to the device
					sink k(m, out);
					const float tolerance = k_tolerance / std::max(scale_of(m), 1e-3f);
					if(FAILED(g->Widen(width, s.Get(), nullptr, tolerance, &k))) return false;

					rule = k.rule;
					return true;
				}
			} // namespace raster
		} // namespace draw
	} // namespace display
} // namespace yurba
