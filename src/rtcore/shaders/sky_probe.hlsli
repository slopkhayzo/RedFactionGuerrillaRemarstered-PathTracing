#pragma once
// The sky as the game draws it, by direction: what a ray that gets out sees. The game lights its shade with an ambient
// colour of its own (a bluish one by day on Mars), not with the sky it draws (red to orange), so a door or a window let
// in that ambient colour, not the sky behind them. sky_update.hlsl learns the drawn sky from the pixels that show it
// (the previous frame's colour where neither frame had a surface: the far plane, not the landmark layer), away from the
// sun's disk and glow (its light comes as the sun's, sun_at), into an octahedral map of the whole sphere (32 x 32
// texels of about 6 degrees); sky_resolve.hlsl averages it over frames. OpenRFG64: sky_resolve.hlsl also lays the game's
// own sky dome (its ten colours and its fog, as rfg-skybox draws them) over every direction, so the sky is known from
// the first frame and follows a district's or an hour's change at once; what was seen stays over it for 5 seconds.
// Without the dome's colours it keeps the mean of what it saw for the directions not seen yet. Below the horizon, and
// before any sky is known, the game's own ambient colours stay.
//
// The sky the game draws is far darker than its ambient colour (about 0.1 against 0.4 in its shaders' units by day: it
// lit its shade brighter than its sky would), so GI.SkyDrawn (sky_probe.z) has three settings: 0 the game's ambient
// colour; 1 the drawn sky's colour (each direction's, relative to the others) at the brightness of the game's ambient;
// 2 the drawn sky as it is; values between blend.
RWStructuredBuffer<uint> sky_accum : register(u4);    // per texel: r, g, b sums (1/256 units), count
RWStructuredBuffer<float4> sky_value : register(u5);  // per texel: rgb the radiance, a non-zero where known;
                                                      // [kSkyTexels]: their mean (a 1); then sky_resolve.hlsl's own

static const uint kSkyRes = 32u;
static const uint kSkyTexels = kSkyRes * kSkyRes;

// Octahedral mapping of a unit direction to [0, 1]^2 (y up).
float2 sky_oct(float3 d) {
    const float3 a = abs(d);
    float2 p = d.xz / max(a.x + a.y + a.z, 1e-6);
    if (d.y < 0.0) p = (1.0 - abs(p.yx)) * float2(p.x >= 0.0 ? 1.0 : -1.0, p.y >= 0.0 ? 1.0 : -1.0);
    return p * 0.5 + 0.5;
}

uint sky_texel(float3 d) {
    const uint2 t = min(uint2(sky_oct(d) * float(kSkyRes)), uint2(kSkyRes - 1u, kSkyRes - 1u));
    return t.y * kSkyRes + t.x;
}

// OpenRFG64: the map along dir, bilinear between its four nearest texels (those known; the mean where none is): read
// at a single texel, a window's mirror showed the sky as flat triangles (the octahedral map's cells, ~6 degrees).
// The upper hemisphere is the map's inner diamond: no seams to wrap there.
float3 sky_map(float3 dir, float3 fallback) {
    const float2 g = sky_oct(dir) * float(kSkyRes) - 0.5;
    const float2 f = g - floor(g);
    const int2 c0 = int2(floor(g));
    float3 sum = 0.0;
    float wsum = 0.0;
    [unroll] for (uint i = 0; i < 4u; ++i) {
        const int2 o = int2(i & 1u, i >> 1);
        const uint2 c = uint2(clamp(c0 + o, int2(0, 0), int2(kSkyRes - 1u, kSkyRes - 1u)));
        const float w = (o.x ? f.x : 1.0 - f.x) * (o.y ? f.y : 1.0 - f.y);
        const float4 v = sky_value[c.y * kSkyRes + c.x];
        if (w > 0.0 && asuint(v.a) != 0u) {
            sum += v.rgb * w;
            wsum += w;
        }
    }
    return wsum > 1e-4 ? sum / wsum : fallback;
}

// The sky's radiance along dir (the game's units over pi): the game's ambient model (`model`, its value straight up
// being `model_up`) toward the drawn sky, by sky_probe.z (GI.SkyDrawn, above), where some sky has been seen.
float3 sky_drawn(float3 dir, float3 model, float3 model_up) {
    if (sky_probe.x == 0.0 || dir.y < 0.0 || sky_probe.z <= 0.0) return model;
    const float4 mean = sky_value[kSkyTexels];
    if (mean.a == 0.0) return model;
    const float3 drawn = sky_map(dir, mean.rgb);
    const float3 lw = float3(0.2126, 0.7152, 0.0722);
    const float scale = dot(model_up, lw) / max(dot(mean.rgb, lw), 1e-6);  // the drawn sky at the game's brightness
    const float3 tinted = drawn * scale;
    return sky_probe.z <= 1.0 ? lerp(model, tinted, sky_probe.z) : lerp(tinted, drawn, saturate(sky_probe.z - 1.0));
}
