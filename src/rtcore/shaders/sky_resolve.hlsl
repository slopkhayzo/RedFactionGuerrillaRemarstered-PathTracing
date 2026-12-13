// The drawn sky (sky_probe.hlsli), pass 2 of 2, one group, a texel a thread.
//
// OpenRFG64: the sky is known from the first frame. The game draws its sky dome (rfg-skybox, object_skybox.cpp) from ten
// colours (frame_scene.h sky_colors, in sky_dome below): west rows 0-4 and east rows 5-9 from the horizon up, each
// direction's row 0.5 (asin(y) 8 / pi + 4 y) between them and the two sides blended by acos(-x) / pi (world x), then
// faded to the game's fog colour by the fog along the dome's (stretched to the far clip, its height scaled by 100 m over
// 5) as the game's fog falls off with height. This pass lays that over every direction. What the screen showed of the
// sky (sky_update.hlsl: its clouds, its stars and moons, which the dome leaves out) stays over it for the directions seen
// in the last 5 seconds, and the ratio of what was seen to the dome's there tints the rest (clouds dim it, and the
// game's units may differ). Without the dome's colours (a retail build) the pass learns the sky as before: the
// directions seen in the last half minute, their mean for the others, the game's ambient before any.
//
// The map and its mean follow what this pass works out over about a dozen frames (kFollow) rather than taking it at once:
// a direction coming into view or leaving it, the ratio moving, or the game's colours changing with a sector or the time
// of day would otherwise change the light the rays bring back from one frame to the next, and the lighting flickered.
//
// sky_value: [0, kSkyTexels) the map the rays read, [kSkyTexels] its mean, then what was learnt of each direction (rgb,
// a the frame it was last seen plus one, asuint), then the learnt over the dome's (rgb, a 1 once set).

#include "trace_common.hlsli"

// rtcore.cpp writes these after the emitters (gi_trace.hlsl declares the same buffer without them)
cbuffer Emitters : register(b2) {
    uint4 emitter_head;
    float4 emitter_data[128];
    uint4 emitter_tex[16];
    float4 sky_dome[10];  // the game's ten colours (rgb)
    float4 sky_dome2;     // x: 1 with them; y: the far clip (m)
};

RWStructuredBuffer<uint> frame_counts : register(u6);  // the frame's counters: the map's mean for the log, from uint 48

static const uint kLearnt = kSkyTexels + 1u;
static const uint kRatio = kSkyTexels * 2u + 1u;
static const float kFollow = 0.08;  // of the way to the new value each frame: about 95 % in 36 frames

// slot i of sky_value toward c (a 1, asuint) from what it held, at once when it held nothing or something not finite
void follow(uint i, float3 c) {
    const float4 old = sky_value[i];
    const bool had = asuint(old.a) != 0u && all(isfinite(old.rgb));
    sky_value[i] = float4(had ? lerp(old.rgb, c, kFollow) : c, asfloat(1u));
}

groupshared float4 gs_learnt[32];  // per wave: the learnt sky's sum (rgb) and its texels
groupshared float4 gs_seen[32];    // the dome's sum over the same texels (rgb)
groupshared float4 gs_dome[32];    // the dome's sum over the upper half (rgb) and its texels
groupshared float4 gs_ratio;

// OpenRFG64 Fog.SkyHaze (cloud2.w: the far plane, 0 off): the map's colour c along dir under the fog the screen lays over
// the sky (fog_apply.hlsl), so that the GI's and the reflections' sky low over the horizon has the haze the screen shows.
// As fog in the open there: the game's fog colour (its light 1 over it, fog_common.hlsli fog_light), over pi as the map.
float3 hazed(float3 dir, float3 c) {
    if (cloud2.w <= 0.0) return c;
    const float t = fog_transmittance(dir * cloud2.w);
    return lerp(fog_color.rgb / PI, c, saturate(t));
}

// A texel's direction (the centre of its cell of sky_oct's map)
float3 sky_dir(uint t) {
    const float2 p = (float2(float(t % kSkyRes), float(t / kSkyRes)) + 0.5) / float(kSkyRes) * 2.0 - 1.0;
    float3 d = float3(p.x, 1.0 - abs(p.x) - abs(p.y), p.y);
    if (d.y < 0.0) d.xz = (1.0 - abs(d.zx)) * float2(d.x >= 0.0 ? 1.0 : -1.0, d.z >= 0.0 ? 1.0 : -1.0);
    return normalize(d);
}

// The game's sky dome along d (rfg-skybox_s: its vertex shader's colour and fog, its pixel shader's mix), over pi
float3 dome_sky(float3 d) {
    const float y = saturate(d.y);
    const float side = acos(clamp(-d.x, -1.0, 1.0)) / PI;
    const float row = 0.5 * (asin(y) * 8.0 / PI + 4.0 * y);
    const uint i = min(uint(row), 3u);
    const float f = saturate(row - float(i));
    const float3 west = lerp(sky_dome[i].rgb, sky_dome[i + 1u].rgb, f);
    const float3 east = lerp(sky_dome[i + 5u].rgb, sky_dome[i + 6u].rgb, f);
    float3 c = lerp(west, east, side);
    // the fog: the dome's point at far clip across and 200 y + 95 m up, its height then taken from the sky's fog offset
    // (100 m) less the camera's height twice over (the shader's own sums: its sky position and the camera's both in
    // render-offset space, the offset also less the camera's real height); fog (trace_common): a, b, c of fogDistance
    const float dy = 200.0 * y + 195.0 - 2.0 * cam_origin.y - world.y;
    const float across = sky_dome2.y * sqrt(max(1.0 - y * y, 0.0));
    const float dist = sqrt(across * across + dy * dy);
    const float bd = dy * fog.y;
    const float height = abs(dy) > 0.01 && bd != 0.0 ? (1.0 - exp(-bd)) / bd : 1.0;
    const float tau = height * dist * fog.x - fog.z;
    const float through = isfinite(tau) ? min(exp(-tau), 1.0) : 0.0;
    c = lerp(fog_color.rgb, c, through);
    return max(c, 0.0) / PI;
}

// The sum of v over the group into `out` (each wave's sum into gs, a groupshared array of 32, then those)
#define GROUP_SUM(out, v, gs)                                             {                                                                         const float4 w_ = WaveActiveSum(v);                                   const uint lanes_ = WaveGetLaneCount();                               if (WaveIsFirstLane()) gs[t / lanes_] = w_;                           GroupMemoryBarrierWithGroupSync();                                    out = float4(0.0, 0.0, 0.0, 0.0);                                     for (uint k_ = 0u; k_ < 1024u / lanes_; ++k_) out += gs[k_];      }

[numthreads(1024, 1, 1)]
void main(uint3 id : SV_DispatchThreadID) {
    const uint t = id.x;
    const bool dome = sky_dome2.x != 0.0;
    const uint now = shadow.w + 1u;
    // what was learnt of this direction: toward this frame's samples (over about 10 frames; its first at once), forgotten
    // when not seen for 5 seconds over the dome (half a minute without it)
    float4 v = sky_value[kLearnt + t];
    const uint n = sky_accum[t * 4u + 3u];
    if (n) {
        const float3 mean = float3(sky_accum[t * 4u], sky_accum[t * 4u + 1u], sky_accum[t * 4u + 2u]) / (256.0 * float(n));
        v = float4(asuint(v.a) != 0u ? lerp(v.rgb, mean, 0.1) : mean, asfloat(now));
        sky_value[kLearnt + t] = v;
        sky_accum[t * 4u + 0u] = 0u;
        sky_accum[t * 4u + 1u] = 0u;
        sky_accum[t * 4u + 2u] = 0u;
        sky_accum[t * 4u + 3u] = 0u;
    } else if (asuint(v.a) != 0u && now - asuint(v.a) > (dome ? 300u : 1800u)) {
        v = float4(0.0, 0.0, 0.0, 0.0);
        sky_value[kLearnt + t] = v;
    }
    const bool seen = asuint(v.a) != 0u;
    const float3 dir = sky_dir(t);
    const bool upper = dir.y >= 0.0;
    const float3 a = dome ? dome_sky(dir) : float3(0.0, 0.0, 0.0);

    float4 learnt, seenDome, upperDome;
    GROUP_SUM(learnt, seen ? float4(v.rgb, 1.0) : float4(0.0, 0.0, 0.0, 0.0), gs_learnt);
    GROUP_SUM(seenDome, seen ? float4(a, 0.0) : float4(0.0, 0.0, 0.0, 0.0), gs_seen);
    GROUP_SUM(upperDome, upper ? float4(a, 1.0) : float4(0.0, 0.0, 0.0, 0.0), gs_dome);

    if (!dome) {  // as before: the directions seen, their mean for the others
        if (seen)
            follow(t, hazed(sky_dir(t), v.rgb));
        else
            sky_value[t] = float4(0.0, 0.0, 0.0, 0.0);
        if (t == 0u) {
            const float3 m = learnt.w > 0.0 ? learnt.rgb / learnt.w : float3(0.0, 0.0, 0.0);
            if (learnt.w > 0.0) {
                const float4 old = sky_value[kSkyTexels];
                sky_value[kSkyTexels] = float4(old.a != 0.0 && all(isfinite(old.rgb)) ? lerp(old.rgb, m, kFollow) : m, 1.0);
            } else {
                sky_value[kSkyTexels] = float4(0.0, 0.0, 0.0, 0.0);
            }
            frame_counts[48] = asuint(m.r);
            frame_counts[49] = asuint(m.g);
            frame_counts[50] = asuint(m.b);
            frame_counts[51] = uint(learnt.w);
            frame_counts[58] = 0u;
            frame_counts[59] = 0u;
            frame_counts[62] = 0u;
            frame_counts[63] = 0u;
        }
        return;
    }

    // the learnt sky over the dome's where both are (16 directions at least), each channel within 1/4 to 4, followed over
    // about 20 frames and kept while none are seen
    if (t == 0u) {
        float4 r = sky_value[kRatio];
        if (r.a == 0.0) r = float4(1.0, 1.0, 1.0, 1.0);
        if (learnt.w >= 16.0) {
            const float3 q = clamp(learnt.rgb / max(seenDome.rgb, 1e-6), 0.25, 4.0);
            if (all(isfinite(q))) r.rgb = lerp(r.rgb, q, 0.05);
        }
        sky_value[kRatio] = r;
        gs_ratio = r;
    }
    GroupMemoryBarrierWithGroupSync();
    const float3 ratio = gs_ratio.rgb;
    follow(t, hazed(dir, seen ? v.rgb : a * ratio));
    if (t == 0u) {
        // the map's mean over the upper half: the learnt where seen, the dome's (tinted) elsewhere
        const float3 learntUp = learnt.rgb;  // sky_update.hlsl learns the upper half alone
        const float3 sum = learntUp + ratio * max(upperDome.rgb - seenDome.rgb, 0.0);
        const float3 m = upperDome.w > 0.0 ? sum / upperDome.w : float3(0.0, 0.0, 0.0);
        const float4 old = sky_value[kSkyTexels];
        sky_value[kSkyTexels] = float4(old.a != 0.0 && all(isfinite(old.rgb)) ? lerp(old.rgb, m, kFollow) : m, 1.0);
        const float3 lm = learnt.w > 0.0 ? learnt.rgb / learnt.w : float3(0.0, 0.0, 0.0);
        const float3 dm = upperDome.w > 0.0 ? upperDome.rgb / upperDome.w : float3(0.0, 0.0, 0.0);
        frame_counts[48] = asuint(lm.r);
        frame_counts[49] = asuint(lm.g);
        frame_counts[50] = asuint(lm.b);
        frame_counts[51] = uint(learnt.w);
        frame_counts[58] = asuint(dm.r);
        frame_counts[59] = asuint(dm.g);
        frame_counts[62] = asuint(dm.b);
        frame_counts[63] = asuint(dot(ratio, float3(0.2126, 0.7152, 0.0722)));
    }
}
