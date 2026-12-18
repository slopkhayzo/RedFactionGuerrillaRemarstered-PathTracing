#pragma once
// The volumetric fog's grid and how it is lit (fog_common.hlsli's; OpenRFG (VOM): apart, for the GI's rays too:
// gi_trace.hlsl, Fog.LightsSurfaces). Its includer has trace_common.hlsli (the frame's constants) first.

SamplerState linear_clamp : register(s0);

// x, y: froxels across the screen; z: slices in depth
uint3 froxel_count() { return uint3(uint(fog3.x), uint(fog3.y), uint(fog2.w)); }

// OpenRFG64: fog_vis holds grids one after the other in depth (kVisGrids n slices): the froxels' light (grid 0), then
// the share of their sky rays that met something within kRoof (grid 1, x: the indoor dust's gate) and, OpenRFG (VOM),
// the light the surfaces around send into them, scattered toward the camera (grid 1, yzw: Fog.Bounce, fog_inject.hlsl
// bounce_air), then the emitters' and the traced lights' light they scatter toward the camera (grid 2, rgb:
// emitters.hlsli emitter_light_air; averaged over its own frames, Fog.LightsHistory). The froxel's coloured light is
// grid 2's rgb plus grid 1's yzw. The texture
// coordinate in depth for slice coordinate s (0 to n) of grid g, kept within the grid's own texel centres so that
// filtering never reads another (as the clamp sampler at the ends).
static const uint kVisGrids = 3;
float vis_depth_tc(float s, uint n, uint g) { return (clamp(s, 0.5, float(n) - 0.5) + float(g * n)) / float(kVisGrids * n); }
// OpenRFG (VOM): fog_ratio's two grids: the light ratio and the dust (grid 0), then the emitters' light scattered
// toward the camera up to each slice's far end (grid 1, rgb, in the game's units: fog_integrate.hlsl)
float ratio_depth_tc(float s, uint n, uint g) { return (clamp(s, 0.5, float(n) - 0.5) + float(g * n)) / float(2 * n); }

// The view depth at slice coordinate s (0: the grid's near end fog2.y, slices fog2.w: its far end fog2.z), exponential:
// each slice as much deeper as the one before.
float slice_depth(float s) { return fog2.y * exp2(s / fog2.w * log2(fog2.z / fog2.y)); }
float depth_slice(float z) { return fog2.w * log2(max(z, 1e-4) / fog2.y) / log2(fog2.z / fog2.y); }

// The ray through the screen position uv (0 to 1, y down), its forward component 1: the point at view depth z is
// cam_origin + r z.
float3 view_ray_uv(float2 uv) {
    const float2 ndc = float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
    return (ndc.x / proj.x) * cam_right.xyz + (ndc.y / proj.y) * cam_up.xyz + cam_forward.xyz;
}

// The light a froxel scatters toward the camera, over the game's fog's (1: as much), from how much of the sun and of the
// sky reaches it; dir: from the camera toward it (unit). The sun's share is weighted by the scattering's forward peak
// (Henyey-Greenstein, g = fog2.x: more of it toward the sun), so that its shadows stand out more looking that way; fog
// that the sun and the sky both reach gives 1 in every direction.
float fog_light(float vis_sun, float vis_sky, float3 dir) {
    if (sun.w == 0.0 || fog_color.w <= 0.0) return vis_sky;
    const float share = min(fog_color.w, 1.0);
    const float g = fog2.x;
    const float c = dot(dir, normalize(sun.xyz));
    const float p = (1.0 - g * g) / pow(max(1.0 + g * g - 2.0 * g * c, 1e-4), 1.5);
    return (share * p * vis_sun + (1.0 - share) * vis_sky) / (share * p + (1.0 - share));
}
