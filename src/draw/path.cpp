#include <yurba/display/draw.h>

namespace yurba
{
	namespace display
	{
		namespace draw
		{
			path::path() : m(std::make_shared<data>())
			{
			}

			path path::from_rect(const rect& r)
			{
				path p;
				p.m->type = kind::rect;
				p.m->box = r;
				return p;
			}

			path path::from_ellipse(point center, float rx, float ry)
			{
				path p;
				p.m->type = kind::ellipse;
				p.m->center = center;
				p.m->rx = rx;
				p.m->ry = ry;
				return p;
			}

			path path::from_rounded_rect(const rect& r, float rx, float ry)
			{
				path p;
				p.m->type = kind::rounded_rect;
				p.m->box = r;
				p.m->rx = rx;
				p.m->ry = ry;
				return p;
			}

			path path::from_rounded_box(const rounded_box& b)
			{
				const rect& r = b.r;
				const auto& [tl, tr, br, bl] = b.radii;
				if(tl.width <= 0 && tr.width <= 0 && br.width <= 0 && bl.width <= 0) return from_rect(r);

				figure f;
				const auto line = [&](float x, float y)
				{
					segment s;
					s.p[0] = {x, y};
					f.segments.push_back(s);
				};

				const auto arc = [&](float x, float y, size radii)
				{
					if(radii.width <= 0) return;

					segment s;
					s.kind = segment::arc;
					s.p[0] = {x, y};
					s.radii = radii;
					f.segments.push_back(s);
				};

				f.start = {r.left + tl.width, r.top};
				line(r.right - tr.width, r.top);
				arc(r.right, r.top + tr.height, tr);
				line(r.right, r.bottom - br.height);
				arc(r.right - br.width, r.bottom, br);
				line(r.left + bl.width, r.bottom);
				arc(r.left, r.bottom - bl.height, bl);
				line(r.left, r.top + tl.height);
				arc(r.left + tl.width, r.top, tl);
				f.closed = true;

				path p;
				p.m->rule = fill_rule::even_odd;
				p.m->figures = {f};
				return p;
			}

			path path::from_group(const std::vector<path>& parts, fill_rule rule)
			{
				path p;
				p.m->type = kind::group;
				p.m->parts = parts;
				p.m->rule = rule;
				return p;
			}

			path path::transformed(const matrix& t) const
			{
				path p;
				p.m->type = kind::transformed;
				p.m->parts = {*this};
				p.m->transform = t;
				return p;
			}

			path path::combined(const path& other, combine mode) const
			{
				path p;
				p.m->type = kind::combined;
				p.m->parts = {*this, other};
				p.m->mode = mode;
				return p;
			}

			path::data& path::own()
			{
				if(m.use_count() > 1)
				{
					auto copy = std::make_shared<data>();
					copy->type = m->type;
					copy->rule = m->rule;
					copy->figures = m->figures;
					copy->box = m->box;
					copy->center = m->center;
					copy->rx = m->rx;
					copy->ry = m->ry;
					copy->parts = m->parts;
					copy->transform = m->transform;
					copy->mode = m->mode;
					m = std::move(copy);
				}

				m->made.reset();
				return *m;
			}

			void path::move_to(point p)
			{
				data& d = own();
				figure f;
				f.start = p;

				// a figure with nothing drawn yet is replaced
				if(!d.figures.empty() && d.figures.back().segments.empty() && !d.figures.back().closed)
					d.figures.back() = f;
				else
					d.figures.push_back(f);
			}

			void path::line_to(point p)
			{
				if(m->figures.empty())
				{
					move_to(p);
					return;
				}

				data& d = own();
				if(d.figures.back().closed)
				{
					figure f;
					f.start = d.figures.empty() ? p : d.figures.back().start;
					d.figures.push_back(f);
				}

				segment s;
				s.kind = segment::line;
				s.p[0] = p;
				d.figures.back().segments.push_back(s);
			}

			void path::cubic_to(point c1, point c2, point end)
			{
				data& d = own();
				if(d.figures.empty() || d.figures.back().closed)
				{
					figure f;
					f.start = d.figures.empty() ? c1 : d.figures.back().start;
					d.figures.push_back(f);
				}

				segment s;
				s.kind = segment::cubic;
				s.p[0] = c1;
				s.p[1] = c2;
				s.p[2] = end;
				d.figures.back().segments.push_back(s);
			}

			void path::arc_to(point end, size radii, float rotation, bool clockwise, bool large)
			{
				data& d = own();
				if(d.figures.empty() || d.figures.back().closed)
				{
					figure f;
					f.start = d.figures.empty() ? end : d.figures.back().start;
					d.figures.push_back(f);
				}

				segment s;
				s.kind = segment::arc;
				s.p[0] = end;
				s.radii = radii;
				s.rotation = rotation;
				s.clockwise = clockwise;
				s.large = large;
				d.figures.back().segments.push_back(s);
			}

			void path::close()
			{
				data& d = own();
				if(!d.figures.empty()) d.figures.back().closed = true;
			}

			void path::add_figure(const figure& f)
			{
				own().figures.push_back(f);
			}

			void path::set_fill_rule(fill_rule rule)
			{
				own().rule = rule;
			}

			bool path::empty() const
			{
				return m->type == kind::figures && m->figures.empty();
			}
		} // namespace draw
	} // namespace display
} // namespace yurba
