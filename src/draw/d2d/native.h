#pragma once

#include "shared.h"
#include <yurba/display/draw.h>

namespace yurba
{
	namespace display
	{
		namespace draw
		{
			// The Direct2D objects behind the draw types, for code that calls Direct2D itself.
			namespace d2d
			{
				using Microsoft::WRL::ComPtr;

				inline D2D1_POINT_2F to_d2d(point p)
				{
					return {p.x, p.y};
				}

				inline D2D1_RECT_F to_d2d(const rect& r)
				{
					return {r.left, r.top, r.right, r.bottom};
				}

				inline D2D1_MATRIX_3X2_F to_d2d(const matrix& m)
				{
					return D2D1::Matrix3x2F(m.m11, m.m12, m.m21, m.m22, m.dx, m.dy);
				}

				inline D2D1_COLOR_F to_d2d(const color& c)
				{
					return {c.r, c.g, c.b, c.a};
				}

				inline point from_d2d(D2D1_POINT_2F p)
				{
					return {p.x, p.y};
				}

				inline rect from_d2d(const D2D1_RECT_F& r)
				{
					return {r.left, r.top, r.right, r.bottom};
				}

				inline matrix from_d2d(const D2D1_MATRIX_3X2_F& m)
				{
					return {m._11, m._12, m._21, m._22, m._31, m._32};
				}

				inline color from_d2d(const D2D1_COLOR_F& c)
				{
					return {c.r, c.g, c.b, c.a};
				}

				ID2D1DeviceContext5* native(context& c);
				ID2D1Image* native(image& i);
				ID2D1Bitmap1* native(bitmap& b);
				ID2D1Effect* native(effect& e);
				ID2D1Geometry* native(const path& p);
				// the brush p is drawn with, made on c
				ComPtr<ID2D1Brush> brush(context& c, const paint& p);
				ComPtr<ID2D1StrokeStyle1> stroke_style(const stroke& s);

				bitmap_ptr wrap(ComPtr<ID2D1Bitmap1> b);
				effect_ptr wrap(ComPtr<ID2D1Effect> e);
				path wrap(ComPtr<ID2D1Geometry> g);
				// a context for a device context made elsewhere, kept alive by the returned object
				std::unique_ptr<context> wrap(ID2D1DeviceContext5* dc);
				// the Direct2D backend's device, whichever backend device::get() gives
				device& backend_device();
			} // namespace d2d
		} // namespace draw
	} // namespace display
} // namespace yurba
