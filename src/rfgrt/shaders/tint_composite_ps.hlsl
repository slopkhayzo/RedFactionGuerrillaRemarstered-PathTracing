// OpenRFG64: what the clear glass in front of each pixel does to its colour (GI.GlassTint; the core's view_tint.hlsl: rgb,
// 1 where there is no glass) multiplied into the lit opaque scene (render/gi.cpp on_lit), blended as scene * rgb (ZERO,
// SRC_COLOR), before the glass itself is drawn over it.
Texture2D<float4> tintTex : register(t0);

float4 main(float4 pos : SV_Position) : SV_Target
{
    const float3 t = tintTex.Load(int3(int2(pos.xy), 0)).rgb;
    return float4(all(t == t) ? saturate(t) : float3(1.0, 1.0, 1.0), 1.0);
}
