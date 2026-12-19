// One pass of an effect graph: each output texel from its inputs, which are transparent outside their areas.
// Positions are image pixels; texel (0, 0) of a texture is at its origin.
// Vulkan (compiled with SPIRV defined): the bindings display::gpu expects, clip space with y down
#ifdef SPIRV
#define AT(slot) [[vk::binding(slot, 0)]]
#define CLIP_Y(y) (-(y))
#else
#define AT(slot)
#define CLIP_Y(y) (y)
#endif

AT(0) cbuffer filter_pass : register(b0)
{
	float4 out_rect;   // the texels written
	float2 out_size;
	float2 out_origin;
	float4 a_area;     // input a: where it has content
	float4 a_map;      // origin, 1 / size
	float4 b_area;
	float4 b_map;
	float4 params;     // opacity; blur: sigma, radius, direction; resample: scale, offset, stretch
	float4 tint;       // shadow colour, premultiplied
	float4 rows[5];    // colour matrix; affine: the inverse as m11 m12 m21 m22, dx dy
	uint4 mode;        // pass, its mode, flags, the inputs' alpha modes (2 bits each: premultiplied, ignore, straight)
	uint4 tables[64];  // table transfer: 256 bytes for each of r, g, b, a
};

static const uint k_copy = 0;
static const uint k_color_matrix = 1;
static const uint k_blur = 2;
static const uint k_affine = 3;
static const uint k_composite = 4;
static const uint k_blend = 5;
static const uint k_alpha_mask = 6;
static const uint k_resample = 7;
static const uint k_tables = 8;
static const uint k_morphology = 9;
static const uint k_arithmetic = 10;

static const uint k_clamp = 1;
static const uint k_nearest = 2;
// blur: the first pass of a shadow keeps alpha only, the last tints it
static const uint k_alpha_only = 4;
static const uint k_tinted = 8;
// blur: the edge pixels go on past the edge (a hard border)
static const uint k_edge = 16;
static const uint k_dilate = 32;

AT(16) Texture2D a_tex : register(t0);
AT(17) Texture2D b_tex : register(t1);
AT(48) SamplerState point_smp : register(s0);

float4 vs_main(uint corner : SV_VertexID) : SV_Position
{
	const float2 uv = float2(corner & 1, corner >> 1);
	const float2 p = lerp(out_rect.xy, out_rect.zw, uv);
	return float4(p.x / out_size.x * 2.0 - 1.0, CLIP_Y(1.0 - p.y / out_size.y * 2.0), 0.0, 1.0);
}

// the texel at image pixel p, a pixel centre, premultiplied
float4 texel(Texture2D t, float4 area, float4 map, uint alpha_mode, float2 p)
{
	if(any(p < area.xy) || any(p >= area.zw)) return 0.0;

	float4 c = t.SampleLevel(point_smp, (p - map.xy) * map.zw, 0);
	if(alpha_mode == 1) c.a = 1.0;
	if(alpha_mode == 2) c.rgb *= c.a;

	return c;
}

float4 at_a(float2 p)
{
	return texel(a_tex, a_area, a_map, mode.w & 3, p);
}

float4 at_b(float2 p)
{
	return texel(b_tex, b_area, b_map, (mode.w >> 2) & 3, p);
}

// a at any point, bilinear between pixel centres
float4 bilinear_a(float2 p)
{
	const float2 f = p - 0.5;
	const float2 base = floor(f);
	const float2 w = f - base;
	const float2 c = base + 0.5;

	const float4 top = lerp(at_a(c), at_a(c + float2(1, 0)), w.x);
	const float4 bottom = lerp(at_a(c + float2(0, 1)), at_a(c + float2(1, 1)), w.x);
	return lerp(top, bottom, w.y);
}

float4 blur(float2 p)
{
	const float sigma = params.x;
	const int radius = (int) params.y;
	const float2 step = params.zw;
	const bool alpha_only = (mode.z & k_alpha_only) != 0;
	const bool edge = (mode.z & k_edge) != 0;

	float4 sum = 0.0;
	float total = 0.0;
	for(int k = -radius; k <= radius; ++k)
	{
		const float w = exp(-0.5 * k * k / (sigma * sigma));
		const float2 q = p + step * k;
		const float4 c = at_a(edge ? clamp(q, a_area.xy + 0.5, a_area.zw - 0.5) : q);
		sum += w * (alpha_only ? c.aaaa : c);
		total += w;
	}

	sum /= total;
	return (mode.z & k_tinted) ? tint * sum.a : sum;
}

float4 color_matrix(float4 c)
{
	const float3 straight = c.a > 0.0 ? c.rgb / c.a : 0.0;
	float4 o = straight.r * rows[0] + straight.g * rows[1] + straight.b * rows[2] + c.a * rows[3] + rows[4];
	if(mode.z & k_clamp) o = saturate(o);

	const float a = saturate(o.a);
	return float4(o.rgb * a, a);
}

float from_table(uint channel, float v)
{
	const uint at = channel * 256 + (uint) (saturate(v) * 255.0 + 0.5);
	const uint four = tables[at >> 4][(at >> 2) & 3];
	return ((four >> ((at & 3) * 8)) & 255) / 255.0;
}

float4 table_transfer(float4 c)
{
	const float3 straight = c.a > 0.0 ? c.rgb / c.a : 0.0;
	const float a = from_table(3, c.a);
	return float4(from_table(0, straight.r) * a, from_table(1, straight.g) * a, from_table(2, straight.b) * a, a);
}

// each channel's largest or smallest value within params.y pixels along params.zw
float4 morphology(float2 p)
{
	const int radius = (int) params.y;
	const bool dilate = (mode.z & k_dilate) != 0;

	float4 best = at_a(p);
	for(int k = -radius; k <= radius; ++k)
	{
		const float4 c = at_a(p + params.zw * k);
		best = dilate ? max(best, c) : min(best, c);
	}

	return best;
}

float4 arithmetic(float4 s, float4 d)
{
	return saturate(params.x * s * d + params.y * s + params.z * d + params.w);
}

// Porter-Duff: s over, in, out... d
float4 composite(uint m, float4 s, float4 d)
{
	float fs = 1.0;
	float fd = 1.0 - s.a;
	switch(m)
	{
	case 1: fs = 1.0 - d.a; fd = 1.0; break;
	case 2: fs = d.a; fd = 0.0; break;
	case 3: fs = 0.0; fd = s.a; break;
	case 4: fs = 1.0 - d.a; fd = 0.0; break;
	case 5: fs = 0.0; fd = 1.0 - s.a; break;
	case 6: fs = d.a; fd = 1.0 - s.a; break;
	case 7: fs = 1.0 - d.a; fd = s.a; break;
	case 8: fs = 1.0 - d.a; fd = 1.0 - s.a; break;
	case 9: fs = 1.0; fd = 1.0; break;
	case 10:
	case 11: fs = 1.0; fd = 0.0; break;
	// mask_invert: the target's colours inverted, times the image's colours, where the image is
	case 12: return float4(d.rgb * (1.0 - s.a) + (d.a - d.rgb) * s.rgb, d.a);
	}

	return saturate(s * fs + d * fd);
}

float luminosity(float3 c)
{
	return dot(c, float3(0.3, 0.59, 0.11));
}

float3 set_luminosity(float3 c, float l)
{
	c += l - luminosity(c);

	const float lum = luminosity(c);
	const float lo = min(c.r, min(c.g, c.b));
	const float hi = max(c.r, max(c.g, c.b));
	if(lo < 0.0) c = lum + (c - lum) * lum / (lum - lo);
	if(hi > 1.0) c = lum + (c - lum) * (1.0 - lum) / (hi - lum);

	return c;
}

float saturation_of(float3 c)
{
	return max(c.r, max(c.g, c.b)) - min(c.r, min(c.g, c.b));
}

float3 set_saturation(float3 c, float s)
{
	const float lo = min(c.r, min(c.g, c.b));
	const float hi = max(c.r, max(c.g, c.b));
	return hi > lo ? (c - lo) * s / (hi - lo) : 0.0;
}

float color_burn(float s, float d)
{
	if(d >= 1.0) return 1.0;
	if(s <= 0.0) return 0.0;

	return 1.0 - min(1.0, (1.0 - d) / s);
}

float color_dodge(float s, float d)
{
	if(d <= 0.0) return 0.0;
	if(s >= 1.0) return 1.0;

	return min(1.0, d / (1.0 - s));
}

float soft_light(float s, float d)
{
	if(s <= 0.5) return d - (1.0 - 2.0 * s) * d * (1.0 - d);

	const float g = d <= 0.25 ? ((16.0 * d - 12.0) * d + 4.0) * d : sqrt(d);
	return d + (2.0 * s - 1.0) * (g - d);
}

// the separable blend modes, in draw::blend_mode's order
float blend_channel(uint m, float s, float d)
{
	float r = s;
	switch(m)
	{
	case 0: r = s * d; break;
	case 1: r = s + d - s * d; break;
	case 2: r = min(s, d); break;
	case 3: r = max(s, d); break;
	case 5: r = color_burn(s, d); break;
	case 6: r = max(0.0, s + d - 1.0); break;
	case 9: r = color_dodge(s, d); break;
	case 10: r = min(1.0, s + d); break;
	case 11: r = d <= 0.5 ? 2.0 * s * d : 1.0 - 2.0 * (1.0 - s) * (1.0 - d); break;
	case 12: r = soft_light(s, d); break;
	case 13: r = s <= 0.5 ? 2.0 * s * d : 1.0 - 2.0 * (1.0 - s) * (1.0 - d); break;
	case 14: r = s <= 0.5 ? color_burn(2.0 * s, d) : color_dodge(2.0 * s - 1.0, d); break;
	case 15: r = saturate(d + 2.0 * s - 1.0); break;
	case 16: r = s <= 0.5 ? min(d, 2.0 * s) : max(d, 2.0 * s - 1.0); break;
	case 17: r = s + d >= 1.0 ? 1.0 : 0.0; break;
	case 18: r = abs(s - d); break;
	case 19: r = s + d - 2.0 * s * d; break;
	case 24: r = max(0.0, d - s); break;
	case 25: r = s <= 0.0 ? 1.0 : min(1.0, d / s); break;
	}

	return r;
}

float3 blend_colors(uint m, float3 s, float3 d)
{
	float3 r = float3(blend_channel(m, s.r, d.r), blend_channel(m, s.g, d.g), blend_channel(m, s.b, d.b));
	switch(m)
	{
	case 7: r = luminosity(s) < luminosity(d) ? s : d; break;
	case 8: r = luminosity(s) < luminosity(d) ? d : s; break;
	case 20: r = set_luminosity(set_saturation(s, saturation_of(d)), luminosity(d)); break;
	case 21: r = set_luminosity(set_saturation(d, saturation_of(s)), luminosity(d)); break;
	case 22: r = set_luminosity(s, luminosity(d)); break;
	case 23: r = set_luminosity(d, luminosity(s)); break;
	}

	return r;
}

// W3C compositing: the blend where both are, each alone where only it is
float4 blend(uint m, float4 s, float4 d)
{
	if(s.a <= 0.0) return d;
	if(d.a <= 0.0) return s;

	const float3 b = blend_colors(m, s.rgb / s.a, d.rgb / d.a);
	const float both = s.a * d.a;
	return float4(s.rgb * (1.0 - d.a) + d.rgb * (1.0 - s.a) + both * b, s.a + d.a - both);
}

// dissolve: each pixel the image's colour, opaque, with the chance of its alpha, or the target's
float4 dissolve(float2 p, float4 s, float4 d)
{
	uint h = (uint) p.x * 73856093u ^ (uint) p.y * 19349663u;
	h = (h ^ (h >> 13)) * 1274126177u;
	const float chance = (h & 0xffffu) / 65536.0;

	return chance < s.a ? float4(s.rgb / s.a, 1.0) : d;
}

// Catmull-Rom, the cubic Direct2D uses
float catmull_rom(float x)
{
	x = abs(x);
	if(x < 1.0) return (1.5 * x - 2.5) * x * x + 1.0;
	if(x < 2.0) return ((-0.5 * x + 2.5) * x - 4.0) * x + 2.0;

	return 0.0;
}

// along x (mode.y 0) or y: the input at p * scale + offset, the kernel stretched when making smaller; past the edges
// of a the edge texels go on
float4 resampled(float2 p)
{
	const bool across = mode.y == 0;
	const float at = (across ? p.x : p.y) * params.x + params.y;
	const float stretch = params.z;
	const float lo = across ? a_area.x : a_area.y;
	const float hi = across ? a_area.z : a_area.w;
	const int first = (int) ceil(at - 0.5 - 2.0 * stretch);
	const int last = (int) floor(at - 0.5 + 2.0 * stretch);

	float4 sum = 0.0;
	float weights = 0.0;
	for(int k = first; k <= last; ++k)
	{
		const float w = catmull_rom((k + 0.5 - at) / stretch);
		const float c = clamp(k + 0.5, lo + 0.5, hi - 0.5);
		sum += w * at_a(across ? float2(c, p.y) : float2(p.x, c));
		weights += w;
	}

	return weights != 0.0 ? sum / weights : 0.0;
}

float4 ps_main(float4 pos : SV_Position) : SV_Target
{
	const float2 p = pos.xy + out_origin;
	switch(mode.x)
	{
	case k_color_matrix:
		return color_matrix(at_a(p));
	case k_blur:
		return blur(p);
	case k_affine:
	{
		const float2 back = float2(p.x * rows[0].x + p.y * rows[0].z + rows[1].x, p.x * rows[0].y + p.y * rows[0].w + rows[1].y);
		return (mode.z & k_nearest) ? at_a(floor(back) + 0.5) : bilinear_a(back);
	}
	case k_composite:
		return composite(mode.y, at_b(p), at_a(p));
	case k_blend:
		return mode.y == 4 ? dissolve(p, at_b(p), at_a(p)) : blend(mode.y, at_b(p), at_a(p));
	case k_alpha_mask:
		return at_a(p) * at_b(p).a;
	case k_resample:
		return resampled(p);
	case k_tables:
		return table_transfer(at_a(p));
	case k_morphology:
		return morphology(p);
	case k_arithmetic:
		return arithmetic(at_b(p), at_a(p));
	}

	return at_a(p) * params.x;
}
