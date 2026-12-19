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

					// The fill rule is applied to each sub-row's summed area: edges of different winding meeting in one
					// pixel are then wrong only within a quarter of it.
					constexpr int k_subrows = 4;
					constexpr int k_band = k_rows * k_subrows;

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

								m_start = m_m.apply(p);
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

					float coverage_of(float s, fill_rule rule)
					{
						s = std::abs(s);
						if(rule == fill_rule::nonzero) return std::min(s, 1.0f);

						s = std::fmod(s, 2.0f);
						return s > 1 ? 2 - s : s;
					}

					uint8_t alpha_of(float c)
					{
						return static_cast<uint8_t>(std::clamp(c, 0.0f, 1.0f) * 255 + 0.5f);
					}

					int floor_div(int v, int d)
					{
						return v >= 0 ? v / d : -((-v + d - 1) / d);
					}

					struct cell
					{
							int x = 0;
							// in sub-rows
							int row = 0;
							float delta = 0;
					};

					// A line's cells in one sub-row, from xa to xb over height d (1 for the whole sub-row). Prefix sums along
					// the sub-row give each pixel the part of it right of the line times d; every pixel past the line gets all of d.
					void row_cells(int row, float xa, float xb, float d, int right, std::vector<cell>& out)
					{
						const float lo = std::min(xa, xb);
						const float hi = std::max(xa, xb);
						const int first = static_cast<int>(std::floor(lo));
						const int last = std::min(static_cast<int>(std::floor(hi)), right - 1);
						if(first >= right) return;

						// the integral of the part of a pixel right of x = v, the pixel's left edge at 0
						const auto k = [](float v)
						{
							return v <= 0 ? v : v >= 1 ? 0.5f : v - v * v / 2;
						};

						float prev = 0;
						for(int x = first; x <= last; ++x)
						{
							const float c = hi > lo ? d * (k(hi - x) - k(lo - x)) / (hi - lo) : d * std::clamp(x + 1 - lo, 0.0f, 1.0f);
							out.push_back({x, row, c - prev});
							prev = c;
						}

						if(last + 1 < right) out.push_back({last + 1, row, d - prev});
					}

					void cells_of(line l, const area& clip, std::vector<cell>& out)
					{
						float dir = 1;
						if(l.y0 > l.y1)
						{
							std::swap(l.x0, l.x1);
							std::swap(l.y0, l.y1);
							dir = -1;
						}

						const float top = static_cast<float>(clip.top);
						const float bottom = static_cast<float>(clip.bottom);
						if(l.y1 <= top || l.y0 >= bottom || l.y0 == l.y1) return;

						const float left = static_cast<float>(clip.left);
						const float right = static_cast<float>(clip.right);
						const float dxdy = (l.x1 - l.x0) / (l.y1 - l.y0);
						const float ya = std::max(l.y0, top);
						const float yb = std::min(l.y1, bottom);

						// right of the clip a line covers nothing in it, left of it all of it
						const auto x_at = [&](float y)
						{
							return std::clamp(l.x0 + (y - l.y0) * dxdy, left, right);
						};

						for(int row = static_cast<int>(std::floor(ya * k_subrows)); row < yb * k_subrows; ++row)
						{
							const float r0 = std::max(ya, static_cast<float>(row) / k_subrows);
							const float r1 = std::min(yb, static_cast<float>(row + 1) / k_subrows);
							if(r1 <= r0) continue;

							// cut where the line crosses the clip's sides, so each piece stays straight after the clamp
							float ys[4] = {r0, r1, r1, r1};
							int n = 2;
							if(dxdy != 0)
							{
								for(float side : {left, right})
								{
									const float y = l.y0 + (side - l.x0) / dxdy;
									if(y > r0 && y < r1) ys[n++] = y;
								}

								std::sort(ys, ys + n);
							}

							for(int s = 0; s + 1 < n; ++s)
							{
								const float dy = ys[s + 1] - ys[s];
								if(dy > 0) row_cells(row, x_at(ys[s]), x_at(ys[s + 1]), dir * dy * k_subrows, clip.right, out);
							}
						}
					}

					// One band's strips and spans, left to right, neighbours of a kind joined.
					class band_writer
					{
						public:
							band_writer(coverage& out, int y, int top, int bottom) : m_out(out), m_y(y), m_top(top), m_bottom(bottom) {}

							// a stretch where each row's coverage stays the same
							void flat(int x0, int x1, const float* rows)
							{
								if(x1 <= x0) return;

								uint8_t a[k_rows];
								bool full = true;
								bool empty = true;
								for(int r = 0; r < k_rows; ++r)
								{
									a[r] = valid(r) ? alpha_of(rows[r]) : 0;
									full = full && (a[r] == 255 || !valid(r));
									empty = empty && a[r] == 0;
								}

								if(empty) return close();
								if(full) return add_span(x0, x1);

								open_strip(x0);
								for(int x = x0; x < x1; ++x)
									for(int r = 0; r < k_rows; ++r)
										m_rows[r].push_back(a[r]);

								m_end = x1;
							}

							// four columns of four rows
							void tile(int x0, const uint8_t (&a)[k_rows][k_rows])
							{
								bool full = true;
								bool empty = true;
								for(int r = 0; r < k_rows; ++r)
								{
									for(int c = 0; c < k_rows; ++c)
									{
										full = full && (a[r][c] == 255 || !valid(r));
										empty = empty && a[r][c] == 0;
									}
								}

								if(empty) return close();
								if(full) return add_span(x0, x0 + k_rows);

								open_strip(x0);
								for(int c = 0; c < k_rows; ++c)
									for(int r = 0; r < k_rows; ++r)
										m_rows[r].push_back(a[r][c]);

								m_end = x0 + k_rows;
							}

							void close()
							{
								if(m_strip)
								{
									strip s;
									s.x = m_start;
									s.y = m_y;
									s.w = m_end - m_start;
									s.alpha = static_cast<uint32_t>(m_out.alpha.size());

									for(int r = 0; r < k_rows; ++r)
									{
										m_out.alpha.insert(m_out.alpha.end(), m_rows[r].begin(), m_rows[r].end());
										m_rows[r].clear();
									}

									m_out.strips.push_back(s);
								}

								if(m_span) m_spans.push_back({m_start, std::max(m_y, m_top), m_end, std::min(m_y + k_rows, m_bottom)});

								m_strip = false;
								m_span = false;
							}

							const std::vector<span>& spans() const { return m_spans; }

						private:
							bool valid(int r) const { return m_y + r >= m_top && m_y + r < m_bottom; }

							void open_strip(int x0)
							{
								if(m_strip && m_end == x0) return;

								close();
								m_strip = true;
								m_start = x0;
							}

							void add_span(int x0, int x1)
							{
								if(!m_span || m_end != x0)
								{
									close();
									m_span = true;
									m_start = x0;
								}

								m_end = x1;
							}

							coverage& m_out;
							int m_y;
							int m_top;
							int m_bottom;
							bool m_strip = false;
							bool m_span = false;
							int m_start = 0;
							int m_end = 0;
							std::vector<uint8_t> m_rows[k_rows];
							std::vector<span> m_spans;
					};

					// each pixel row's coverage: its sub-rows' together
					void pixel_rows(const float (&acc)[k_band], fill_rule rule, float (&rows)[k_rows])
					{
						for(int r = 0; r < k_rows; ++r)
						{
							float sum = 0;
							for(int s = 0; s < k_subrows; ++s)
								sum += coverage_of(acc[r * k_subrows + s], rule);

							rows[r] = sum / k_subrows;
						}
					}

					// the band of cells from i on; returns where the next band starts
					size_t fill_band(const std::vector<cell>& cells, size_t i, fill_rule rule, const area& clip, band_writer& w, int y)
					{
						const int band = floor_div(cells[i].row, k_band);
						const auto in_band = [&](size_t k)
						{
							return k < cells.size() && floor_div(cells[k].row, k_band) == band;
						};

						float acc[k_band] = {};
						float rows[k_rows];
						int from = clip.left;

						while(in_band(i))
						{
							const int tx = floor_div(cells[i].x, k_rows) * k_rows;

							// no cells between the last tile and this one: each row keeps its coverage
							pixel_rows(acc, rule, rows);
							w.flat(from, std::min(tx, clip.right), rows);

							uint8_t a[k_rows][k_rows] = {};
							for(int c = 0; c < k_rows; ++c)
							{
								const int x = tx + c;
								for(; in_band(i) && cells[i].x == x; ++i)
									acc[cells[i].row - y * k_subrows] += cells[i].delta;

								if(x < clip.left || x >= clip.right) continue;

								pixel_rows(acc, rule, rows);
								for(int r = 0; r < k_rows; ++r)
									a[r][c] = alpha_of(rows[r]);
							}

							w.tile(tx, a);
							from = tx + k_rows;
						}

						pixel_rows(acc, rule, rows);
						w.flat(from, clip.right, rows);
						w.close();
						return i;
					}
				} // namespace

				void coverage::clear()
				{
					strips.clear();
					spans.clear();
					alpha.clear();
				}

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

				void fill(const std::vector<line>& lines, fill_rule rule, const area& clip, coverage& out)
				{
					if(clip.right <= clip.left || clip.bottom <= clip.top) return;

					std::vector<cell> cells;
					for(const line& l : lines)
						cells_of(l, clip, cells);

					if(cells.empty()) return;

					const auto by_band = [](const cell& a, const cell& b)
					{
						const int ba = floor_div(a.row, k_band);
						const int bb = floor_div(b.row, k_band);
						return ba != bb ? ba < bb : a.x < b.x;
					};
					std::sort(cells.begin(), cells.end(), by_band);

					// spans that end on the current band's top, to grow by the same span below
					std::vector<size_t> above;
					std::vector<size_t> now;

					size_t i = 0;
					while(i < cells.size())
					{
						const int y = floor_div(cells[i].row, k_band) * k_rows;
						band_writer w(out, y, clip.top, clip.bottom);
						i = fill_band(cells, i, rule, clip, w, y);

						now.clear();
						for(const span& sp : w.spans())
						{
							const auto same = [&](size_t k)
							{
								const span& o = out.spans[k];
								return o.left == sp.left && o.right == sp.right && o.bottom == sp.top;
							};

							auto it = std::find_if(above.begin(), above.end(), same);
							if(it != above.end())
							{
								out.spans[*it].bottom = sp.bottom;
								now.push_back(*it);
								continue;
							}

							now.push_back(out.spans.size());
							out.spans.push_back(sp);
						}

						std::swap(above, now);
					}
				}
			} // namespace raster
		} // namespace draw
	} // namespace display
} // namespace yurba
