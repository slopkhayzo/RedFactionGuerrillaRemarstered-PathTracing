// The volumetric fog, pass 2 of 3: front to back along each column of froxels, the light the fog scatters toward the
// camera up to each slice's far end, over what the game's fog scatters up to there (fogColor (1 - T)): the ratio R
// (fog_light's, weighted by how much of the fog each slice holds), so that the light of the fog in front of a surface
// is fogColor R (1 - T), T the game's transmittance to it (fog_apply.hlsl). R is 1 where the sun and the sky reach all
// of the fog on the way (the game's fog), less where they do not; never more. With fog4.y (Fog.Filter) each froxel's
// light is first averaged with its neighbours' across the screen in its slice (a 3x3 tent: four bilinear reads at the
// corners between froxels), which takes most of the noise each froxel's average keeps and softens a shaft's edge by
// about a froxel.
// OpenRFG64: and the indoor dust (Fog.IndoorDust, probe.z: its extinction per metre), in the air under a ceiling: most
// of its sky rays meeting something within fog_inject's kRoof (kDustRoofFrom to kDustRoofAll), and its sky hidden (the
// froxel's sky visibility under kDustSkyOpen, all of it under kDustSkyShut; not at the foot of an outdoor wall). A rock
// arch or an overhang high above gives none (its open air is no room: that dust glowed in great noisy shafts). Within
// kDustNear of the camera (none beyond kDustFar), and never taking more than kDustMost of the light along a line of
// sight (a long room seen end to end glowed as a wall). Unlike the game's
// fog it has a density of its own, so it is integrated here whole: its light from the sun (the froxel's sun visibility,
// weighted by the scattering's forward peak: the light shafts through the windows and the grates) and from the sky (its
// visibility: what comes in through the openings), each per unit of the light, and its transmittance. fog_apply.hlsl
// colours them with the sun's and the sky's light. Nothing more is traced: the froxels' rays (fog_inject.hlsl) say it.
//   u0 (RGBA16F): R at each slice's far end; g, b: the dust's light up to there from the sun and from the sky; a: its
//   transmittance up to there
#include "fog_common.hlsli"
Texture3D<float4> fog_vis : register(t3);
RWTexture3D<float4> fog_ratio : register(u0);

static const float kDustSkyOpen = 0.5;   // sky visibility from which the air has no dust
static const float kDustSkyShut = 0.1;   // and under which it has all of it
static const float kDustRoofFrom = 0.4;  // the share of sky rays meeting a ceiling from which there is dust
static const float kDustRoofAll = 0.8;   // and from which all of it
static const float kDustNear = 25.0;     // metres from the camera (view depth) within which all of it
static const float kDustFar = 40.0;      // and from which none
static const float kDustMost = 0.25;     // the most of the light the dust takes along a line of sight
// OpenRFG (VOM): the emitters' light the fog scatters, over the irradiance they give a white surface facing them: an even
// scattering's 1/(4 pi) over a matt surface's 1/pi
static const float kFogLocalLight = 0.25;

// grid g of fog_vis (0: the light, 1: the near-roof share and the surfaces' light, 2: the lights': fog_model.hlsli)
float4 vis_grid(uint3 id, uint3 n, uint g) {
    if (fog4.y == 0.0) return fog_vis[uint3(id.xy, id.z + g * n.z)];
    const float2 texel = 1.0 / float2(n.xy);
    const float3 c = float3((float2(id.xy) + 0.5) * texel, vis_depth_tc(float(id.z) + 0.5, n.z, g));
    const float3 dx = float3(0.5 * texel.x, 0.0, 0.0), dy = float3(0.0, 0.5 * texel.y, 0.0);
    return 0.25 * (fog_vis.SampleLevel(linear_clamp, c - dx - dy, 0) + fog_vis.SampleLevel(linear_clamp, c + dx - dy, 0) +
                   fog_vis.SampleLevel(linear_clamp, c - dx + dy, 0) + fog_vis.SampleLevel(linear_clamp, c + dx + dy, 0));
}
float2 vis_at(uint3 id, uint3 n) { return vis_grid(id, n, 0).xy; }

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
    const uint3 n = froxel_count();
    if (any(id.xy >= n.xy)) return;
    const float3 r = view_ray_uv((float2(id.xy) + 0.5) / float2(n.xy));
    const float3 dir = normalize(r);
    const float len = length(r);  // metres along the ray a metre of view depth
    // the dust's scattering toward the camera, its forward peak (as fog_light's: 1 when even)
    float phase = 1.0;
    if (sun.w != 0.0) {
        const float g = fog2.x, c = dot(dir, normalize(sun.xyz));
        phase = (1.0 - g * g) / pow(max(1.0 + g * g - 2.0 * g * c, 1e-4), 1.5);
    }
    float before = 1.0, s = 0.0;
    float3 local = 0.0;  // OpenRFG (VOM): the emitters' light scattered toward the camera so far, the game's units
    float dustT = 1.0;
    float2 dust = 0.0;  // its light from the sun, from the sky
    for (uint k = 0; k < n.z; ++k) {
        const float t = fog_transmittance(r * slice_depth(float(k + 1)));
        const float2 v = vis_at(uint3(id.xy, k), n);
        const float m = fog_light(v.x, v.y, dir);
        s += m * max(before - t, 0.0);
        // (the emitters' and the lights' light, grid 2, and the surfaces', grid 1's yzw: fog_model.hlsli)
        const float4 g1 = vis_grid(uint3(id.xy, k), n, 1);
        local += (vis_grid(uint3(id.xy, k), n, 2).rgb + g1.yzw) * (kFogLocalLight * max(before - t, 0.0));
        before = t;
        const float z0 = k == 0 ? 0.0 : slice_depth(float(k));
        if (probe.z > 0.0 && z0 < kDustFar && dustT > 1.0 - kDustMost) {
            const float roofed = smoothstep(kDustRoofFrom, kDustRoofAll, g1.x);
            const float indoor = roofed * smoothstep(kDustSkyOpen, kDustSkyShut, v.y);
            const float z1 = slice_depth(float(k + 1));
            const float near = 1.0 - smoothstep(kDustNear, kDustFar, 0.5 * (z0 + z1));
            // (at most what is left of kDustMost)
            const float taken = min(1.0 - exp(-probe.z * indoor * near * len * (z1 - z0)), 1.0 - (1.0 - kDustMost) / dustT);
            dust += dustT * taken * float2(sun.w != 0.0 ? phase * v.x : 0.0, v.y);
            dustT *= 1.0 - taken;
        }
        fog_ratio[uint3(id.xy, k)] = float4(1.0 - t > 1e-5 ? saturate(s / (1.0 - t)) : m, dust, dustT);
        fog_ratio[uint3(id.xy, k + n.z)] = float4(local, 0.0);  // OpenRFG (VOM)
    }
}
