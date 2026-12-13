// The volumetric fog, pass 3 of 3: per pixel, the fog in front of its opaque surface, into the texture the plugin
// blends over the lit scene at the end of the game's lighting passes (render/gi.cpp, on_lit), whose lit shaders leave
// their own fog out where this one is there (patch/fog.h):
//   rgb: the light the fog scatters toward the camera, fogColor R (1 - T); alpha: T, the game's transmittance to the
//   surface (per pixel here, per vertex in the game), at least 1e-4
// R read between froxels at the surface's depth (fog_integrate.hlsl); beyond the grid's far end the fog is taken as lit
// as in the open. 0 where the main scene has no surface (the sky, the landmark layer): the game's fog stays there
// (OpenRFG64: with the indoor dust on, the dust alone there, over the game's fog: main).
// And the same in front of the nearest clear glass (fog4.z): at the view depth the glass's light pass keeps for it
// (glass_light.hlsl, glass_raw's alpha at t4), into glass_fog (u7, the plugin's), which the patched glass shader reads
// at t21 and puts over the glass and what it reflects in place of the game's fog (patch/glass.h); 0 where no glass. The
// game drew that glass with its own fog: none within its start (Fog.Near), no shade, tinted by the glass's colour.
// OpenRFG64: plus the indoor dust (fog_integrate.hlsl, probe.z): its light from the sun and the sky (gba's g, b) in
// the sun's colour and the sky's (the game's ambient), tinted by the fog's colour, and its transmittance with the fog's.
#include "fog_common.hlsli"
#include "glass_common.hlsli"
Texture3D<float4> fog_ratio : register(t3);

// The dust's colour: Mars's, a warm tan (the fog's hue took some sectors' grey-teal into blue shafts), over the share
// of the light it scatters (a dust's albedo; brightness probe.w, Fog.IndoorDustLight)
static const float kDustAlbedo = 0.25;
static const float3 kDustColour = float3(1.0, 0.78, 0.58);
float3 dust_tint() { return kDustColour * (kDustAlbedo * probe.w); }
Texture2D<float4> glass_raw : register(t4);
RWTexture2D<float4> fog_out : register(u0);
RWTexture2D<float4> glass_fog : register(u7);

// The fog between the camera and the point v away from it (on the ray through the screen position uv): rgb its light
// toward the camera, a its transmittance (at least 1e-4).
float4 fog_to(float3 v, float2 uv, uint3 n) {
    const float z = dot(v, cam_forward.xyz);
    const float t = fog_transmittance(v);
    float s;
    float4 f;
    float3 local = 0.0;  // OpenRFG (VOM): the emitters' light the fog scatters toward the camera (fog_integrate.hlsl)
    if (z <= fog2.z) {
        f = fog_ratio.SampleLevel(linear_clamp, float3(uv, ratio_depth_tc(depth_slice(z) - 0.5, n.z, 0)), 0);
        local = fog_ratio.SampleLevel(linear_clamp, float3(uv, ratio_depth_tc(depth_slice(z) - 0.5, n.z, 1)), 0).rgb;
        s = f.x * (1.0 - t);
    } else {
        const float tf = fog_transmittance(v * (fog2.z / z));
        f = fog_ratio.SampleLevel(linear_clamp, float3(uv, ratio_depth_tc(float(n.z) - 0.5, n.z, 0)), 0);
        local = fog_ratio.SampleLevel(linear_clamp, float3(uv, ratio_depth_tc(float(n.z) - 0.5, n.z, 1)), 0).rgb;
        s = f.x * (1.0 - tf) + max(tf - t, 0.0);
    }
    float3 rgb = fog_color.rgb * max(s, 0.0) + max(local, 0.0);
    float dustT = 1.0;
    if (probe.z > 0.0) {  // OpenRFG64: the indoor dust
        rgb += dust_tint() * (max(f.y, 0.0) * sun_color.rgb + max(f.z, 0.0) * ambient.rgb);
        dustT = saturate(f.w);
    }
    return float4(rgb, max(t * dustT, 1e-4));
}

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= size)) return;
    const uint3 n = froxel_count();
    const float2 uv = (float2(id.xy) + 0.5) / float2(size);
    if (fog4.z > 0.0) {
        GlassSample g;
        const bool glass = glass_unpack(glass_raw[id.xy].a, g) && g.t > 0.0;
        glass_fog[id.xy] = glass ? fog_to(view_ray_uv(uv) * g.t, uv, n) : float4(0.0, 0.0, 0.0, 0.0);
    }
    float3 p;
    if (position_at(int2(id.xy), p)) {
        fog_out[id.xy] = fog_to(p - cam_origin.xyz, uv, n);
    } else if (cloud2.w > 0.0) {
        // OpenRFG64 Fog.SkyHaze: the sky and the landmarks as fogged as the terrain at the far plane (cloud2.w, view depth),
        // the same fog_to as a surface there (its light, Fog.Near's share, the indoor dust in front). The game's own sky fog
        // stays under it: low over the horizon, where the terrain's fog reaches all but its colour, they read as one haze
        // (with the game's alone, the land in front faded brighter than the sky and the distant mountains behind it);
        // overhead the fog thins with height and the sky keeps its colour.
        const float4 f = fog_to(view_ray_uv(uv) * cloud2.w, uv, n);
        fog_out[id.xy] = float4(max(f.rgb, 0.0), max(f.a, 1e-4));
    } else if (probe.z > 0.0) {
        // OpenRFG64: the sky and the landmarks (drawn before the lit passes, with the game's own fog, which stays): only
        // the indoor dust in front of them, all of it along the column (fog_integrate ends it by kDustFar), so that the
        // light shafts carry on over the sky seen through an opening
        const float4 f = fog_ratio.SampleLevel(linear_clamp, float3(uv, ratio_depth_tc(float(n.z) - 0.5, n.z, 0)), 0);
        const float3 rgb = dust_tint() * (max(f.y, 0.0) * sun_color.rgb + max(f.z, 0.0) * ambient.rgb);
        fog_out[id.xy] = float4(rgb, max(saturate(f.w), 1e-4));
    } else {
        fog_out[id.xy] = float4(0.0, 0.0, 0.0, 0.0);
    }
}
