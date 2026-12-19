// One quad per instance. Coverage is the area of the pixel inside the shape: exact for axis-aligned edges, from the
// distance and its screen derivative for curves.
// Vulkan (compiled with SPIRV defined): the bindings display::gpu expects, clip space with y down
#ifdef SPIRV
#define AT(slot) [[vk::binding(slot, 0)]]
#define SOURCE(n) [[vk::location(0)]] [[vk::index(n)]]
#define CLIP_Y(y) (-(y))
#else
#define AT(slot)
#define SOURCE(n)
#define CLIP_Y(y) (y)
#endif

AT(0) cbuffer frame : register(b0)
{
	float2 target_size;
	// Direct2D's text contrast with ClearType and in grayscale
	float cleartype_contrast;
	float grayscale_contrast;
	// its gamma curve's coefficients
	float4 text_gamma;
	// the primitive blend: 1 copy, 2 min
	uint blend;
};

struct vs_in
{
	float4 rect : RECT;     // the shape in its own space
	float4 m : XFORM;       // m11, m12, m21, m22
	float4 t : XLATE;       // dx, dy, rx, ry
	float4 s : SHAPE;       // stroke width, flags, stops row, stop count
	float4 color : COLOR;   // premultiplied; for gradients and bitmaps: (-, -, -, opacity)
	float4 p0 : PAINT;      // linear: start, end; radial: center, origin offset; bitmap: uv rect
	float4 pm : PAINTX;     // shape space to paint space: m11, m12, m21, m22
	float4 pt : PAINTT;     // dx, dy; radial: rx, ry
	float4 clip : CLIP;     // device pixels
	float4 box : BOX;       // shadow: the box; path strip: its texel; glyph: its texel in the atlas or the strip texture
	float4 box_rx : BOXRX;  // shadow: the box's radii per corner, top left first, clockwise
	float4 box_ry : BOXRY;
	uint corner : SV_VertexID;
};

struct ps_in
{
	float4 pos : SV_Position;
	float2 local : LOCAL;
	nointerpolation float4 rect : RECT;
	nointerpolation float4 t : XLATE;
	nointerpolation float4 s : SHAPE;
	nointerpolation float4 color : COLOR;
	nointerpolation float4 p0 : PAINT;
	nointerpolation float4 pm : PAINTX;
	nointerpolation float4 pt : PAINTT;
	nointerpolation float4 clip : CLIP;
	nointerpolation float4 box : BOX;
	nointerpolation float4 box_rx : BOXRX;
	nointerpolation float4 box_ry : BOXRY;
};

ps_in vs_main(vs_in v)
{
	const float2 uv = float2(v.corner & 1, v.corner >> 1);

	// a pixel of room around the shape for its soft edge, and half the stroke
	const float sx = max(length(v.m.xy), 1e-6);
	const float sy = max(length(v.m.zw), 1e-6);
	const float2 margin = ((uint) v.s.y & 2048) ? 0.0 : float2(1.0 / sx, 1.0 / sy) + v.s.x * 0.5;
	float2 p = lerp(v.rect.xy - margin, v.rect.zw + margin, uv);
	float2 d = float2(p.x * v.m.x + p.y * v.m.z + v.t.x, p.x * v.m.y + p.y * v.m.w + v.t.y);

	// only the part within the clip
	if(v.m.y == 0.0 && v.m.z == 0.0 && v.m.x > 0.0 && v.m.w > 0.0)
	{
		const float2 in_clip = clamp(d, floor(v.clip.xy), ceil(v.clip.zw));
		if(in_clip.x != d.x) p.x = (in_clip.x - v.t.x) / v.m.x;
		if(in_clip.y != d.y) p.y = (in_clip.y - v.t.y) / v.m.w;
		d = in_clip;
	}

	ps_in o;
	o.pos = float4(d.x / target_size.x * 2.0 - 1.0, CLIP_Y(1.0 - d.y / target_size.y * 2.0), 0.0, 1.0);
	o.local = p;
	o.rect = v.rect;
	o.t = v.t;
	o.s = v.s;
	o.color = v.color;
	o.p0 = v.p0;
	o.pm = v.pm;
	o.pt = v.pt;
	o.clip = v.clip;
	o.box = v.box;
	o.box_rx = v.box_rx;
	o.box_ry = v.box_ry;
	return o;
}

// bitmaps and the glyph atlas
AT(16) Texture2D bitmap_tex : register(t0);
// a gradient per row: texel 2k is stop k's colour (straight alpha), texel 2k + 1 its offset
AT(17) Texture2D stops_tex : register(t1);
// paths: four rows of coverage per strip
AT(18) Texture2D<float> strip_tex : register(t2);
AT(48) SamplerState bitmap_smp : register(s0);

// the part of a pixel of width g centred on x that lies within [lo, hi]
float span(float x, float lo, float hi, float g)
{
	return saturate((x - lo) / g + 0.5) - saturate((x - hi) / g + 0.5);
}

float box_cover(float2 p, float2 lo, float2 hi, float2 g)
{
	if(hi.x <= lo.x || hi.y <= lo.y) return 0.0;

	return span(p.x, lo.x, hi.x, g.x) * span(p.y, lo.y, hi.y, g.y);
}

// signed distance to a box with elliptic corners (exact for circles)
// the size of a pixel in p's space
float pixel_size(float2 p)
{
	return max(sqrt(abs(ddx(p.x) * ddy(p.y) - ddx(p.y) * ddy(p.x))), 1e-6);
}

float rounded_distance(float2 p, float2 lo, float2 hi, float2 r)
{
	const float2 c = (lo + hi) * 0.5;
	const float2 half_size = (hi - lo) * 0.5;
	r = min(r, half_size);
	const float2 q = abs(p - c) - (half_size - r);
	if(r.x <= 0.0 || r.y <= 0.0) return max(q.x, q.y);

	if(q.x > 0.0 && q.y > 0.0)
	{
		// the ellipse's implicit function over its gradient: exact on circles, close on ellipses
		const float l = length(q / r);
		return (l - 1.0) * l / max(length(q / (r * r)), 1e-6);
	}
	if(q.x > 0.0) return q.x - r.x;
	if(q.y > 0.0) return q.y - r.y;

	return max(q.x - r.x, q.y - r.y);
}

float rounded_cover(float2 p, float2 lo, float2 hi, float2 r)
{
	if(hi.x <= lo.x || hi.y <= lo.y) return 0.0;

	return saturate(0.5 - rounded_distance(p, lo, hi, r) / pixel_size(p));
}

// coverage of a box with its own radii per corner
float corners_cover(float2 p, float4 b, float4 rx, float4 ry)
{
	if(b.z <= b.x || b.w <= b.y) return 0.0;

	const bool left = p.x < (b.x + b.z) * 0.5;
	const bool top = p.y < (b.y + b.w) * 0.5;
	const float2 r = top ? (left ? float2(rx.x, ry.x) : float2(rx.y, ry.y)) : (left ? float2(rx.w, ry.w) : float2(rx.z, ry.z));

	return saturate(0.5 - rounded_distance(p, b.xy, b.zw, r) / pixel_size(p));
}

// Abramowitz and Stegun 7.1.26
float erf(float x)
{
	const float t = 1.0 / (1.0 + 0.3275911 * abs(x));
	const float y = 1.0 - ((((1.061405429 * t - 1.453152027) * t + 1.421413741) * t - 0.284496736) * t + 0.254829592) * t * exp(-x * x);
	return x < 0.0 ? -y : y;
}

// how far an elliptic corner of radii rx, ry pulls a row in, d into the corner from its straight edge
float corner_inset(float d, float rx, float ry)
{
	if(d <= 0.0 || ry <= 0.0) return 0.0;

	return rx * (1.0 - sqrt(saturate(1.0 - d * d / (ry * ry))));
}

// where row y of a box with radii per corner starts and ends; empty outside it
float2 row_span(float y, float4 b, float4 rx, float4 ry)
{
	if(y <= b.y || y >= b.w) return float2(0.0, 0.0);

	const float from_top = b.y - y;
	const float from_bottom = y - b.w;

	const float left = max(corner_inset(from_top + ry.x, rx.x, ry.x), corner_inset(from_bottom + ry.w, rx.w, ry.w));
	const float right = max(corner_inset(from_top + ry.y, rx.y, ry.y), corner_inset(from_bottom + ry.z, rx.z, ry.z));

	return float2(b.x + left, b.z - right);
}

// the part of a gaussian of sigma centred on x that lies within [lo, hi]
float gauss_span(float x, float lo, float hi, float k)
{
	return 0.5 * (erf((hi - x) * k) - erf((lo - x) * k));
}

// the rows [lo, hi] of a box with round corners, blurred: exact across, sampled down
float blurred_rows(float2 p, float lo, float hi, float4 b, float4 rx, float4 ry, float sigma, float k)
{
	lo = max(lo, p.y - 4.0 * sigma);
	hi = min(hi, p.y + 4.0 * sigma);
	if(hi <= lo) return 0.0;

	const int n = 12;
	const float step = (hi - lo) / n;

	float sum = 0.0;
	for(int i = 0; i < n; ++i)
	{
		const float y = lo + (i + 0.5) * step;
		const float t = y - p.y;

		const float2 s = row_span(y, b, rx, ry);
		if(s.y > s.x) sum += exp(-t * t / (2.0 * sigma * sigma)) * gauss_span(p.x, s.x, s.y, k);
	}

	return sum * step / (sigma * 2.5066283);
}

// a box with radii per corner blurred by a gaussian of sigma: the corner rows sampled, the straight ones exact
float blurred_box(float2 p, float4 b, float4 rx, float4 ry, float sigma)
{
	if(b.z <= b.x || b.w <= b.y) return 0.0;

	const float k = 0.70710678 / sigma;
	const float mid = (b.y + b.w) * 0.5;
	const float top = min(b.y + max(ry.x, ry.y), mid);
	const float bottom = max(b.w - max(ry.w, ry.z), top);

	float v = gauss_span(p.x, b.x, b.z, k) * gauss_span(p.y, top, bottom, k);
	if(top > b.y) v += blurred_rows(p, b.y, top, b, rx, ry, sigma, k);
	if(b.w > bottom) v += blurred_rows(p, bottom, b.w, b, rx, ry, sigma, k);
	return v;
}

float4 premultiply(float4 c)
{
	return float4(c.rgb * c.a, c.a);
}

static const uint k_row_stops = 64;

// stop k of the gradient from row on: its colour, then its offset
float4 stop_texel(uint row, uint k, uint part)
{
	return stops_tex.Load(int3(2 * (k % k_row_stops) + part, row + k / k_row_stops, 0));
}

// interpolated premultiplied in sRGB, as CSS and Chrome do
float4 gradient(float t, uint row, uint count)
{
	float4 prev = premultiply(stop_texel(row, 0, 0));
	float at = stop_texel(row, 0, 1).x;
	if(t <= at) return prev;

	for(uint k = 1; k < count; ++k)
	{
		const float4 next = premultiply(stop_texel(row, k, 0));
		const float next_at = stop_texel(row, k, 1).x;
		if(t <= next_at) return lerp(prev, next, next_at > at ? (t - at) / (next_at - at) : 1.0);

		prev = next;
		at = next_at;
	}

	return prev;
}

// Direct2D's text blending, measured from its output: contrast that fades out as the text colour gets light, then a
// gamma curve in the coverage whose coefficients the atlas measured per system gamma
float text_contrast(float k, float3 c)
{
	return k * saturate(3.0 - 4.0 * dot(c, float3(0.30, 0.59, 0.11)));
}

float3 enhance_contrast(float3 a, float k)
{
	return a * (k + 1.0) / (a * k + 1.0);
}

float3 gamma_curve(float3 a, float3 f, float4 g)
{
	return a + a * (1.0 - a) * ((g.x * f + g.y) * a + g.z * f + g.w);
}

float spread_t(float t, uint spread)
{
	if(spread == 1) return frac(t);
	if(spread == 2) return 1.0 - abs(frac(t * 0.5) * 2.0 - 1.0);
	return saturate(t);
}

struct ps_out
{
	SOURCE(0) float4 color : SV_Target0;
	// what is left of the target per channel: ClearType covers red, green and blue apart
	SOURCE(1) float4 weights : SV_Target1;
};

// k modulo n, from 0 to n - 1; integer, since float division may land just under a whole number
int wrapped(int k, int n)
{
	const int m = (int) ((uint) abs(k) % (uint) n);
	return k < 0 && m > 0 ? n - m : m;
}

// texel k of a row or column n texels long, past its ends clamped, repeated or mirrored
int extended(int k, int n, uint mode)
{
	if(mode == 1) return wrapped(k, n);

	if(mode == 2)
	{
		const int m = wrapped(k, 2 * n);
		return m < n ? m : 2 * n - 1 - m;
	}

	return clamp(k, 0, n - 1);
}

float4 pattern_texel(int2 k, int2 size, uint flags)
{
	const int2 at = int2(extended(k.x, size.x, (flags >> 3) & 3), extended(k.y, size.y, (flags >> 15) & 3));
	return bitmap_tex.Load(int3(at, 0));
}

// the pattern bitmap at b, in its own pixels: filtered by hand, so that a repeat blends across its seam
float4 pattern(float2 b, uint flags, bool nearest)
{
	uint w;
	uint h;
	bitmap_tex.GetDimensions(w, h);
	const int2 size = int2(w, h);

	// nearest: the texel under b, no blend
	const float2 p = nearest ? floor(b) : b - 0.5;
	const int2 k = int2(floor(p));
	const float2 f = nearest ? 0.0 : p - floor(p);
	const float4 top = lerp(pattern_texel(k, size, flags), pattern_texel(k + int2(1, 0), size, flags), f.x);
	const float4 bottom = lerp(pattern_texel(k + int2(0, 1), size, flags), pattern_texel(k + int2(1, 1), size, flags), f.x);
	return lerp(top, bottom, f.y);
}

// with the copy blend what is under the covered part goes: the weights are the coverage, not the paint's alpha
ps_out primitive(ps_out o, float paint_alpha, float cover)
{
	if(blend == 1) o.weights = paint_alpha > 0.0 ? o.weights / paint_alpha : cover;

	// min: what the shape doesn't cover takes the most it can, so the target stays
	if(blend == 2) o.color += 1.0 - cover;

	return o;
}

// a glyph's coverage in the paint's colour c, blended as Direct2D blends text
ps_out glyph(ps_in i, uint flags, float4 c)
{
	const int2 at = int2(floor(i.local - i.rect.xy));
	const int2 t = int2(i.box.xy);
	const bool cleartype = (flags & 256) != 0;
	float3 g;
	if((flags & 8192) && cleartype)
		g = float3(strip_tex.Load(int3(t.x + at.x * 3, t.y + at.y, 0)), strip_tex.Load(int3(t.x + at.x * 3 + 1, t.y + at.y, 0)),
		           strip_tex.Load(int3(t.x + at.x * 3 + 2, t.y + at.y, 0)));
	else if(flags & 8192)
		g = strip_tex.Load(int3(t + at, 0)).xxx;
	else
		g = cleartype ? bitmap_tex.Load(int3(t + at, 0)).rgb : bitmap_tex.Load(int3(t + at, 0)).aaa;

	ps_out o;
	const float3 straight = c.a > 0.0 ? c.rgb / c.a : 0.0;
	const float k = text_contrast(cleartype ? cleartype_contrast : grayscale_contrast, straight);
	if(cleartype)
	{
		const float3 w = gamma_curve(enhance_contrast(g, k), straight, text_gamma) * c.a;
		o.weights = float4(w, dot(w, 1.0 / 3.0));
		o.color = float4(w * straight, o.weights.a);
		return o;
	}

	const float intensity = dot(straight, float3(0.25, 0.5, 0.25));
	o.color = c * gamma_curve(enhance_contrast(g, k), intensity, text_gamma).x;
	o.weights = o.color.aaaa;
	return o;
}

ps_out ps_main(ps_in i)
{
	const uint flags = (uint) i.s.y;
	const bool stroke = (flags & 1) != 0;
	const uint kind = (flags >> 1) & 3;
	const uint spread = (flags >> 3) & 3;
	const bool rounded = i.t.z > 0.0 && i.t.w > 0.0;
	ps_out o;
	const float2 dp = i.pos.xy;
	const float clip_cover = span(dp.x, i.clip.x, i.clip.z, 1.0) * span(dp.y, i.clip.y, i.clip.w, 1.0);

	// a box shadow: p0 the shape, pm and pt its radii, outside the box (inside it when inset, the shape a hole)
	if(flags & 512)
	{
		const bool inset = (flags & 1024) != 0;
		const float sigma = i.s.z;
		float v = sigma < 0.25 ? corners_cover(i.local, i.p0, i.pm, i.pt) : blurred_box(i.local, i.p0, i.pm, i.pt, sigma);
		const float in_box = corners_cover(i.local, i.box, i.box_rx, i.box_ry);
		v = inset ? (1.0 - v) * in_box : v * (1.0 - in_box);
		v *= clip_cover;
		if(v <= 0.0) discard;

		o.color = i.color * v;
		o.weights = o.color.aaaa;
		return primitive(o, i.color.a, v);
	}

	// the size of a pixel in the shape's space, along each axis
	const float2 g = max(float2(length(float2(ddx(i.local.x), ddy(i.local.x))), length(float2(ddx(i.local.y), ddy(i.local.y)))), 1e-6);

	float cover;
	const float2 lo = i.rect.xy;
	const float2 hi = i.rect.zw;
	if(flags & 2048)
	{
		cover = (flags & 4096) ? 1.0 : strip_tex.Load(int3(i.box.xy + floor(i.local - lo), 0));
		if(flags & 131072) cover = cover > 0.0 ? 1.0 : 0.0;
	}
	else if(!stroke)
	{
		cover = rounded ? rounded_cover(i.local, lo, hi, i.t.zw) : box_cover(i.local, lo, hi, g);
	}
	else
	{
		const float w = i.s.x * 0.5;
		if(rounded)
			cover = rounded_cover(i.local, lo - w, hi + w, i.t.zw + w) - rounded_cover(i.local, lo + w, hi - w, max(i.t.zw - w, 0.0));
		else
			cover = box_cover(i.local, lo - w, hi + w, g) - box_cover(i.local, lo + w, hi - w, g);
		cover = max(cover, 0.0);
	}

	cover *= clip_cover;

	// the quad's margin: a clear, drawn without blending, must not write there
	if(cover <= 0.0) discard;

	float4 c = i.color;
	// the point in the paint's space
	const float2 b = float2(i.local.x * i.pm.x + i.local.y * i.pm.z + i.pt.x, i.local.x * i.pm.y + i.local.y * i.pm.w + i.pt.y);
	if(kind == 3)
	{
		const float2 f = (i.local - lo) / max(hi - lo, 1e-6);
		if(flags & 16384)
			c = pattern(b, flags, i.p0.x > 0.5);
		else
			c = bitmap_tex.Sample(bitmap_smp, lerp(i.p0.xy, i.p0.zw, f));
		if(flags & 32) c.a = 1.0;
		if(flags & 64) c.rgb *= c.a;
		c *= i.color.a;
	}
	else if(kind != 0)
	{
		float t;
		if(kind == 1)
		{
			const float2 dir = i.p0.zw - i.p0.xy;
			t = dot(b - i.p0.xy, dir) / max(dot(dir, dir), 1e-12);
		}
		else
		{
			// the circle through b of the family centred on origin * (1 - t) with radius t
			const float2 radii = max(i.pt.zw, 1e-6);
			const float2 q = (b - i.p0.xy) / radii;
			const float2 o = i.p0.zw / radii;
			const float2 w = q - o;
			const float a = dot(o, o) - 1.0;
			const float bq = 2.0 * dot(w, o);
			const float cq = dot(w, w);
			if(abs(a) < 1e-6)
				t = bq != 0.0 ? -cq / bq : 0.0;
			else
				t = (-bq - sqrt(max(bq * bq - 4.0 * a * cq, 0.0))) / (2.0 * a);
		}

		c = gradient(spread_t(t, spread), (uint) i.s.z, (uint) i.s.w) * i.color.a;
	}

	if(flags & (128 | 256)) return primitive(glyph(i, flags, c * cover), c.a, cover);

	o.color = c * cover;
	o.weights = o.color.aaaa;
	return primitive(o, c.a, cover);
}
