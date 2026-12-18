// Global illumination (research/docs/04 section 6.1), pass 1 of 3: irradiance by path tracing. From each pixel's
// surface (position and normal from the game's depth) a few cosine-weighted rays a frame: one that escapes sees the
// sky, one that hits a surface sees the light that surface sends back (trace_common.hlsli: what the game drew there,
// else a diffuse surface under the sky and the sun). The irradiance goes to `traced` in the game's units: an open
// surface facing up gets the game's own ambient colour, so that the patched shaders, which use it as their ambient,
// keep the game's balance. Passes 2 and 3 average it over frames and neighbours (or DLSS Ray Reconstruction, which with
// a mode below DLAA gets the rays at its render size, each pixel tracing from the frame's pixel under a jittered point
// of it: gi_source, and upscales them).

// OpenRFG (VOM): the characters' posed vertex normals (skinning.h): by the frame's instance index, where its normals
// start in posed_normals (in uints, + 1; 0: none), and those (unorm8 x, y, z a vertex); bound where flags has 512
// (trace_common.hlsli smooth_normal_at)
ByteAddressBuffer posed_table : register(t9);
ByteAddressBuffer posed_normals : register(t10);
#define RT_POSED_NORMALS 1
// OpenRFG (VOM): where flags has 1024, Ray Reconstruction's normal guide (rr_guides.hlsl): each pixel's smooth normal,
// w 2 (0: none, the guide keeps the flat one)
RWTexture2D<float4> smooth_normal_out : register(u7);
#include "trace_common.hlsli"

// The GI census (Telemetry.GiCensus, the core's log): on every 8th pixel in x and y, by the kind of surface (facing up,
// sideways or down; in the sun or not), sums of luminances into the frame's counters from uint 100, five per class: the
// pixels, the traced irradiance (this pass's, before the denoiser: noisy, its mean unbiased), the game's lit colour
// there (the previous frame's), the sun's irradiance (a shadow ray) and the game's own hemispherical ambient for that
// normal (what the patch replaced, without its fake bounce). x 256, each value capped at 64.
RWStructuredBuffer<uint> frame_counts : register(u6);

void census_add(uint cls, float e, float lit, float sun_e, float game) {
    const uint at = 100u + cls * 5u;
    InterlockedAdd(frame_counts[at], 1u);
    InterlockedAdd(frame_counts[at + 1u], uint(clamp(e, 0.0, 64.0) * 256.0));
    InterlockedAdd(frame_counts[at + 2u], uint(clamp(lit, 0.0, 64.0) * 256.0));
    InterlockedAdd(frame_counts[at + 3u], uint(clamp(sun_e, 0.0, 64.0) * 256.0));
    InterlockedAdd(frame_counts[at + 4u], uint(clamp(game, 0.0, 64.0) * 256.0));
}

// Classes: 0 up in the sun, 1 up in shade, 2 sideways in the sun, 3 sideways in shade, 4 down (ceilings, the undersides
// of things: in shade).
void census(int2 px, float3 n, float3 origin, float3 e) {
    const float3 lw = float3(0.2126, 0.7152, 0.0722);
    const float sun_l = dot(sun_at(origin, n), lw);
    const float lit_l = (flags & 16) != 0 ? dot(max(radiance[px].rgb, 0.0), lw) : 0.0;
    const float game_l = dot(lerp(back_ambient.rgb, ambient.rgb, saturate(0.5 + 0.5 * n.y)), lw);
    uint cls;
    if (n.y > 0.7)
        cls = sun_l > 0.0 ? 0u : 1u;
    else if (n.y < -0.7)
        cls = 4u;
    else
        cls = sun_l > 0.0 ? 2u : 3u;
    census_add(cls, dot(e, lw), lit_l, sun_l, game_l);
}

#include "emitters.hlsli"  // OpenRFG (VOM): the emitters, shared with the fog (fog_inject.hlsl)
#include "fog_model.hlsli"  // OpenRFG (VOM): the fog's grid (Fog.LightsSurfaces)

// OpenRFG (VOM) Fog.LightsSurfaces (emitter_fog.y, 0 none): the fog's light on the surfaces around it (a sunlit shaft
// lights the floor and the walls beside it). The two grids fog_inject.hlsl writes in turn; emitter_fog.z says which holds
// the previous frame's (0 or 1; below 0 none), made a shader resource before these rays.
Texture3D<float4> fog_vis_a : register(t3);
Texture3D<float4> fog_vis_b : register(t4);
static const uint kFogSteps = 4;             // points along a ray
static const float kFogReach = 16.0;         // metres of it marched at most
static const float kFogDepth = 3.0;          // and no farther than this optical depth (tau, log2: an eighth left)
static const float kFogLocalLightGi = 0.25;  // fog_integrate.hlsl's kFogLocalLight: the coloured grid's light, the game's units

float4 fog_grid(float2 uv, float s, uint n, uint g) {
    const float3 c = float3(uv, vis_depth_tc(s, n, g));
    return emitter_fog.z < 0.5 ? fog_vis_a.SampleLevel(linear_clamp, c, 0) : fog_vis_b.SampleLevel(linear_clamp, c, 0);
}

// Over the first kFogReach metres of a GI ray from o along d (to tend, what it meets; in thick fog only as far as an
// optical depth of kFogDepth at o's density: the Fortress's, 0.65 a metre, lights a surface from its first few metres,
// which steps of 4 m passed over), kFogSteps points (`jitter`: their
// offset within each step): where the previous frame's grid has one (in its view, within its slices), the light the fog
// there scatters toward o, as fog_integrate.hlsl sums it toward the camera (the game's fog colour times fog_light's share
// of it, with the coloured grid's light: the emitters', the lights', the surfaces'), each over the transmittance it
// takes (the game's height fog, fog_common.hlsli; within the start the camera sees it from, Fog.Near's share of it) and
// the fog in front of it. Where the grid has nothing, nothing. In radiance (the game's colour over pi), as the ray's.
// Nothing beyond is dimmed by it: the game's fog is the artists', not the air's; as thick as Fog.Near makes it indoors,
// and darker than the sky in the open by day, it took more of the rays' light than its own gave (Parker by day: the
// frames 1 to 4 % darker).
float3 fog_along(float3 o, float3 d, float tend, float jitter) {
    if (!(emitter_fog.y > 0.0) || !(emitter_fog.z >= 0.0) || !(fog.x > 0.0)) return 0.0;
    const uint3 n = froxel_count();
    const float dens0 = fog.x * exp(-fog.y * (o.y - cam_origin.y));
    const float step = min(min(tend, kFogReach), kFogDepth / max(dens0, 1e-4)) / float(kFogSteps);
    float3 l = 0.0;
    float t = 1.0;
    for (uint k = 0; k < kFogSteps; ++k) {
        const float3 x = o + d * ((float(k) + jitter) * step);
        const float4 c = x.x * reproject[0] + x.y * reproject[1] + x.z * reproject[2] + reproject[3];
        if (!(c.w > fog2.y)) continue;
        const float2 ndc = c.xy / c.w;
        const float2 uv = float2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5);
        const float s = depth_slice(c.w);
        if (any(uv < 0.0) || any(uv > 1.0) || !(s < float(n.z))) continue;
        // the fog's density there (tau a metre), Fog.Near's share of it within the start the camera sees it from
        const float3 v = x - cam_origin.xyz;
        const float hx = fog.y * v.y;
        const float tauCam = fog.x * length(v) * ((abs(v.y) > 0.01 && abs(hx) > 1e-6) ? (1.0 - exp(-hx)) / hx : 1.0);
        const float dens = fog.x * exp(-hx) * (tauCam < fog.z ? fog.w : 1.0);
        const float ts = exp2(-dens * step);
        const float2 vis = fog_grid(uv, s, n.z, 0u).xy;
        const float3 loc = max(fog_grid(uv, s, n.z, 2u).rgb + fog_grid(uv, s, n.z, 1u).yzw, 0.0);  // (fog_model.hlsli)
        l += (t * (1.0 - ts)) * (fog_color.rgb * fog_light(vis.x, vis.y, d) + kFogLocalLightGi * loc);
        t *= ts;
    }
    return l * (emitter_fog.y / PI);
}

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= gi_size())) return;
    float3 p, n;
    if (!surface_at(gi_source(id.xy), p, n)) {
        traced[id.xy] = float4(0.0, 0.0, 0.0, 0.0);
        return;
    }
    const float dist = length(p - cam_origin.xyz);
    const float3 origin = p + n * (0.02 + 0.002 * dist);
    // OpenRFG (VOM): the rays go round the smooth normal the game shades with, where the mesh has vertex normals
    // (smooth_normal_at), from just off the flat surface; one the smooth normal sends under it is mirrored back up
    float3 ns;
    const bool smooth = smooth_normal_at(p, n, ns);
    if ((flags & 1024u) != 0u) smooth_normal_out[id.xy] = float4(ns, smooth ? 2.0 : 0.0);
    if ((flags & 128) != 0 && all((id.xy & 7u) == 0u)) {  // the census: how many get it
        InterlockedAdd(frame_counts[125], 1u);
        if (smooth) InterlockedAdd(frame_counts[126], 1u);
    }
    const uint rays = max(uint(gi.x), 1u);
    // OpenRFG (VOM) Fog.LightsSurfaces: half the pixels a frame (in turn), twice the weight (the denoiser averages them)
    const bool fogHere = ((id.x + id.y + shadow.w) & 1u) == 0u;
    float3 sum = 0.0;
    for (uint i = 0; i < rays; ++i) {
        const uint h1 = hash((id.x * 73856093u) ^ (id.y * 19349663u) ^ ((shadow.w * 16u + i + 7u) * 83492791u));
        const uint h2 = hash(h1 + 0x9E3779B9u);
        const float3 dir0 = cosine_dir(ns, unit(h1), unit(h2));
        const float3 dir = dot(dir0, n) > 0.0 ? dir0 : reflect(dir0, n);
        RayDesc ray;
        ray.Origin = origin;
        ray.Direction = dir;
        ray.TMin = 0.0;
        ray.TMax = gi.y;
        RayQuery<RAY_FLAG_NONE> q;
        q.TraceRayInline(scene, RAY_FLAG_NONE, 0x01, ray);
        Panes panes = panes_none();
        RT_PROCEED_PANES(q, panes, kDiffuseSpread);
        const bool hit = q.CommittedStatus() == COMMITTED_TRIANGLE_HIT;
        const float tEnd = hit ? q.CommittedRayT() : gi.y;
        // the clear glass it crossed tints what it brings back (GI.WindowTint)
        const float3 through = panes_through(panes, tEnd);
        float3 l = panes_glow(panes, tEnd);  // OpenRFG64: the glow halos it crossed (GI.Glow)
        if (!hit)
            l += through * gi2.y * sky_radiance(dir);  // GI.Sky: the sky as a light
        else
            l += through * gi2.x * shade_hit(origin, dir, q.CommittedRayT(), q.CommittedInstanceID(), q.CommittedGeometryIndex(),
                                               q.CommittedPrimitiveIndex(), q.CommittedTriangleBarycentrics(),
                                               q.CommittedObjectToWorld3x4(), h2 ^ 0x68E31DA4u);
        // the screens' pictures it crosses before that (GI.ScreenLight: screens_along), under GI.Clamp with the rest
        l += screens_along(origin, dir, tEnd);
        // OpenRFG (VOM) Fog.LightsSurfaces: the fog's light on the way
        if (fogHere) l += 2.0 * fog_along(origin, dir, tEnd, unit(hash(h2 ^ 0x2C1B3C6Du)));
        sum += ray_clamp(l);  // OpenRFG64: GI.Clamp
    }
    float3 e = PI * sum / float(rays);  // cosine-weighted: E = pi * the mean radiance
    // OpenRFG64: the emitters' light, sampled toward them (GI.Emitters), at most GI.Clamp x pi
    e += PI * ray_clamp(emitter_light(origin, ns, hash((id.x * 2654435761u) ^ (id.y * 40503u) ^ (shadow.w * 977u) ^ 0xA511E9B3u)) / PI);
    // OpenRFG (VOM) test, RFGRT_LIGHTS_DEBUG (emitter_head.w bits 16-17): the GI's light is only the traced lights' (the
    // game's lights, Lights.PathTraced): 1 without their shadows, 2 as emitter_light gives it (shadowed, with the emitters)
    const uint lightsDebug = (emitter_head.w >> 16) & 3u;
    if (lightsDebug == 1u)
        e = traced_unshadowed(origin, ns);
    else if (lightsDebug == 2u)
        e = emitter_light(origin, ns, hash((id.x * 2654435761u) ^ (id.y * 40503u) ^ (shadow.w * 977u) ^ 0xA511E9B3u));
    // OpenRFG64: nothing not finite goes on into the history and the denoiser's (it stayed there, the light tinted)
    if (!all(isfinite(e))) e = float3(0.0, 0.0, 0.0);
    traced[id.xy] = float4(e, 1.0);
    if ((flags & 128) != 0 && all((id.xy & 7u) == 0u)) census(gi_source(id.xy), n, origin, e);
}
