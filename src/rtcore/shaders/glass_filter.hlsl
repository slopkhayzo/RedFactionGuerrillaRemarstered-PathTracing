// The light of the glass, pass 2 of 2 (after glass_light.hlsl): the light from the sky and the surroundings and the sun's
// visibility it traced (a few rays a pixel, averaged over frames: still grainy) averaged again over the glass around each
// pixel, 25 pixels of a 9 x 9 window weighed by their distance on screen, only those with glass at about the same distance
// (another pane, or what is beyond the glass's edge, stays out); then the sun's light at this pixel added: its colour,
// times that visibility (soft shadows), times the cosine here. Into the texture the patched glass shader reads at t17
// (patch/glass.h):
//   rgb: the irradiance at the glass in the game's units; a: 1 + the sun's visibility there (0 to 1); 0: no glass in
//   front of the pixel.

//
// OpenRFG64: and what the glass reflects (glass_light.hlsl's, t4) into the plugin's texture (u7, the patched glass
// shader's t19: rgb the radiance times the Fresnel term, a that term), blurred a little, the more the further what it
// reflects (up to Reflections.BlurDistance, glass.z, and beyond: the sky), as a pane's slight unevenness and dirt blur
// it: a 5 x 5 tap Gaussian up to kReflBlur pixels across (less for glass far away, which covers fewer), over the glass at
// about the same depth (another pane or what is beyond the edge stays out). It also hides the one ray a pixel's
// aliasing in what a window shows.

#include "trace_common.hlsli"
#include "glass_common.hlsli"
Texture2D<float4> raw : register(t3);       // glass_light.hlsl's
Texture2D<float4> refl_raw : register(t4);  // what the glass reflects, glass_light.hlsl's
RWTexture2D<float4> glass_refl : register(u7);
static const float kReflBlur = 5.0;  // the blur's widest radius (pixels at 1080 lines)

float4 blurred_reflection(int2 px, GlassSample g) {
    const float4 c = refl_raw[px];
    float f0, d0;
    if (!glass_refl_unpack(c.a, f0, d0)) return float4(0.0, 0.0, 0.0, 0.0);
    const float far = glass.z > 0.0 ? saturate(d0 / glass.z) : 0.0;
    const float r = kReflBlur * (float(size.y) / 1080.0) * far * clamp(6.0 / max(g.t, 0.1), 0.35, 1.0);
    if (r < 0.5) return float4(c.rgb, f0);
    const float step = r / 2.0;
    const float tolerance = 0.03 * g.t + 0.05;
    float3 sum = 0.0;
    float fsum = 0.0, wsum = 0.0;
    for (int y = -2; y <= 2; ++y) {
        for (int x = -2; x <= 2; ++x) {
            const int2 q = px + int2(round(float2(x, y) * step));
            if (any(q < 0) || any(q >= int2(size))) continue;
            GlassSample gn;
            if (!glass_unpack(raw[q].a, gn) || abs(gn.t - g.t) > tolerance) continue;
            const float4 n = refl_raw[q];
            float fn, dn;
            if (!glass_refl_unpack(n.a, fn, dn)) continue;
            const float w = exp(-0.5 * float(x * x + y * y));
            sum += n.rgb * w;
            fsum += fn * w;
            wsum += w;
        }
    }
    return wsum > 0.0 ? float4(sum / wsum, fsum / wsum) : float4(c.rgb, f0);
}

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= size)) return;
    const float4 c = raw[id.xy];
    GlassSample g;
    if (!glass_unpack(c.a, g)) {
        traced[id.xy] = float4(0.0, 0.0, 0.0, 0.0);
        glass_refl[id.xy] = float4(0.0, 0.0, 0.0, 0.0);
        return;
    }
    glass_refl[id.xy] = blurred_reflection(int2(id.xy), g);
    const float tolerance = 0.03 * g.t + 0.05;
    float3 sum = 0.0;
    float vis = 0.0, weight = 0.0;
    for (int y = -4; y <= 4; y += 2) {
        for (int x = -4; x <= 4; x += 2) {
            const int2 q = int2(id.xy) + int2(x, y);
            if (any(q < 0) || any(q >= int2(size))) continue;
            const float4 n = raw[q];
            GlassSample gn;
            if (!glass_unpack(n.a, gn) || abs(gn.t - g.t) > tolerance) continue;
            const float w = exp(-0.08 * float(x * x + y * y));
            sum += n.rgb * w;
            vis += gn.vis * w;
            weight += w;
        }
    }
    const float3 indirect = weight > 0.0 ? sum / weight : c.rgb;
    const float v = weight > 0.0 ? saturate(vis / weight) : g.vis;
    const float3 direct = sun.w != 0.0 ? sun_color.rgb * (v * g.cosine) : 0.0;
    traced[id.xy] = float4(max(indirect, 0.0) + direct, 1.0 + v);
}
