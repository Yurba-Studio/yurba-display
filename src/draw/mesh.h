#pragma once

#include <yurba/display/draw.h>

#include <algorithm>
#include <cmath>

namespace yurba
{
	namespace display
	{
		namespace draw
		{
			// Coons patches drawn as a grid of cells, each in the colour at its middle and covering every pixel it touches, so
			// cells meet without gaps: enough cells that the colour changes by about two levels from one to the next and the
			// edges' curves stay within a fraction of a pixel.
			constexpr int k_max_mesh_cells = 64;

			inline point cubic_at(point a, point b, point c, point d, float t)
			{
				const float u = 1 - t;
				const float k0 = u * u * u;
				const float k1 = 3 * u * u * t;
				const float k2 = 3 * u * t * t;
				const float k3 = t * t * t;
				return {k0 * a.x + k1 * b.x + k2 * c.x + k3 * d.x, k0 * a.y + k1 * b.y + k2 * c.y + k3 * d.y};
			}

			// the Coons surface: the edges blended across, less the corners' bilinear part
			inline point coons_at(const coons_patch& patch, float u, float v)
			{
				const point* p = patch.p;
				const point top = cubic_at(p[0], p[1], p[2], p[3], u);
				const point bottom = cubic_at(p[9], p[8], p[7], p[6], u);
				const point left = cubic_at(p[0], p[11], p[10], p[9], v);
				const point right = cubic_at(p[3], p[4], p[5], p[6], v);

				const float k00 = (1 - u) * (1 - v);
				const float k10 = u * (1 - v);
				const float k01 = (1 - u) * v;
				const float k11 = u * v;

				const float x = (1 - v) * top.x + v * bottom.x + (1 - u) * left.x + u * right.x -
				                (k00 * p[0].x + k10 * p[3].x + k01 * p[9].x + k11 * p[6].x);
				const float y = (1 - v) * top.y + v * bottom.y + (1 - u) * left.y + u * right.y -
				                (k00 * p[0].y + k10 * p[3].y + k01 * p[9].y + k11 * p[6].y);

				return {x, y};
			}

			inline color coons_color(const coons_patch& patch, float u, float v)
			{
				const color* c = patch.corner;
				const auto mix = [&](float a, float b, float d, float e)
				{
					return (1 - u) * (1 - v) * a + u * (1 - v) * b + u * v * d + (1 - u) * v * e;
				};

				return {mix(c[0].r, c[1].r, c[2].r, c[3].r), mix(c[0].g, c[1].g, c[2].g, c[3].g), mix(c[0].b, c[1].b, c[2].b, c[3].b),
				        mix(c[0].a, c[1].a, c[2].a, c[3].a)};
			}

			// how far a cubic's control points stray from its chord, in device pixels
			inline float bulge(point a, point b, point c, point d, const matrix& m)
			{
				const point p0 = m.apply(a);
				const point p1 = m.apply(b);
				const point p2 = m.apply(c);
				const point p3 = m.apply(d);

				const auto off = [&](point q)
				{
					const float dx = p3.x - p0.x;
					const float dy = p3.y - p0.y;
					const float length = std::sqrt(dx * dx + dy * dy);
					if(length < 1e-3f) return std::hypot(q.x - p0.x, q.y - p0.y);

					return std::abs((q.x - p0.x) * dy - (q.y - p0.y) * dx) / length;
				};

				return std::max(off(p1), off(p2));
			}

			// cells along one axis: from the colour change between corners a, b and c, d and the bulge of the edges across
			inline int mesh_cells(const color& a, const color& b, const color& c, const color& d, float edge_bulge)
			{
				const auto change = [](const color& x, const color& y)
				{
					return std::max({std::abs(x.r - y.r), std::abs(x.g - y.g), std::abs(x.b - y.b), std::abs(x.a - y.a)});
				};

				const float levels = std::max(change(a, b), change(c, d)) * 255;
				const int for_colour = static_cast<int>(std::ceil(levels / 2));
				const int for_curve = static_cast<int>(std::ceil(std::sqrt(edge_bulge * 4)));
				return std::clamp(std::max(for_colour, for_curve), 1, k_max_mesh_cells);
			}

			// the grid for the patch under m: cells along u (the top edge) and along v
			inline void mesh_grid(const coons_patch& patch, const matrix& m, int& nu, int& nv)
			{
				const point* p = patch.p;
				const color* c = patch.corner;
				const float along_u = std::max(bulge(p[0], p[1], p[2], p[3], m), bulge(p[9], p[8], p[7], p[6], m));
				const float along_v = std::max(bulge(p[3], p[4], p[5], p[6], m), bulge(p[0], p[11], p[10], p[9], m));

				nu = mesh_cells(c[0], c[1], c[3], c[2], along_u);
				nv = mesh_cells(c[0], c[3], c[1], c[2], along_v);
			}

			// cell i, j of an nu by nv grid as a path, and its colour
			inline path mesh_cell(const coons_patch& patch, int i, int j, int nu, int nv, color& c)
			{
				const float u0 = static_cast<float>(i) / nu;
				const float u1 = static_cast<float>(i + 1) / nu;
				const float v0 = static_cast<float>(j) / nv;
				const float v1 = static_cast<float>(j + 1) / nv;
				c = coons_color(patch, (u0 + u1) / 2, (v0 + v1) / 2);

				path cell;
				cell.move_to(coons_at(patch, u0, v0));
				cell.line_to(coons_at(patch, u1, v0));
				cell.line_to(coons_at(patch, u1, v1));
				cell.line_to(coons_at(patch, u0, v1));
				cell.close();
				return cell;
			}
		} // namespace draw
	} // namespace display
} // namespace yurba
