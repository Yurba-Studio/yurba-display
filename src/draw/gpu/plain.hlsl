// Quads on whole pixels in one colour or with a bitmap: no edges, no clip.
// Vulkan (compiled with SPIRV defined): the bindings display::gpu expects, clip space with y down
#ifdef SPIRV
#define AT(slot) [[vk::binding(slot, 0)]]
#define CLIP_Y(y) (-(y))
#else
#define AT(slot)
#define CLIP_Y(y) (y)
#endif

AT(0) cbuffer frame : register(b0)
{
	float2 target_size;
};

struct vs_in
{
	float4 rect : RECT;     // device pixels
	float4 s : SHAPE;       // -, flags as in quad.hlsl
	float4 color : COLOR;   // premultiplied; for bitmaps: (-, -, -, opacity)
	float4 p0 : PAINT;      // bitmap: uv rect
	uint corner : SV_VertexID;
};

struct ps_in
{
	float4 pos : SV_Position;
	float2 uv : LOCAL;
	nointerpolation float4 color : COLOR;
	nointerpolation uint flags : SHAPE;
};

ps_in vs_main(vs_in v)
{
	const float2 at = float2(v.corner & 1, v.corner >> 1);
	const float2 d = lerp(v.rect.xy, v.rect.zw, at);

	ps_in o;
	o.pos = float4(d.x / target_size.x * 2.0 - 1.0, CLIP_Y(1.0 - d.y / target_size.y * 2.0), 0.0, 1.0);
	o.uv = lerp(v.p0.xy, v.p0.zw, at);
	o.color = v.color;
	o.flags = (uint) v.s.y;
	return o;
}

AT(16) Texture2D bitmap_tex : register(t0);
AT(48) SamplerState bitmap_smp : register(s0);

float4 ps_main(ps_in i) : SV_Target0
{
	if((i.flags & 6) == 0) return i.color;

	float4 c = bitmap_tex.SampleLevel(bitmap_smp, i.uv, 0.0);
	if(i.flags & 32) c.a = 1.0;
	if(i.flags & 64) c.rgb *= c.a;
	return c * i.color.a;
}
