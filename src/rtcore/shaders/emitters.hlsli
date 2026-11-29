#pragma once
// OpenRFG64: the frame's emitters and their light, for the GI (gi_trace.hlsl) and, OpenRFG (VOM), the volumetric fog
// (fog_inject.hlsl). Its includer has trace_common.hlsli (the scene, hash, unit) first.

// OpenRFG64: the frame's emitters (frame_scene.h Emitter; render/emitters.h): additive particles, coronas, glowing
// meshes. x: how many; then two float4 each: position and radius, light colour and range.
cbuffer Emitters : register(b2) {
    uint4 emitter_head;     // x: the count; y: asfloat, how far their light goes to grey (GI.EmitterSaturation); OpenRFG
                            // (VOM) z: asfloat, how much they light the fog (emitter_light_air: RFGRT_FOG_LOCALLIGHT)
    float4 emitter_data[128];
    uint4 emitter_tex[16];  // each emitter's texture id + 1 (0: none), four to a row; bit 31: its hue only
};

// How much emitter i may give the surface at p facing n (its light's luminance x cos / d^2, faded out toward its range):
// the odds it is picked.
float emitter_weight(uint i, float3 p, float3 n) {
    const float4 pr = emitter_data[i * 2u], cr = emitter_data[i * 2u + 1u];
    const float3 v = pr.xyz - p;
    const float d2 = dot(v, v);
    if (d2 >= cr.w * cr.w) return 0.0;
    const float c = dot(n, v) * rsqrt(max(d2, 1e-8));
    if (c <= 0.0) return 0.0;
    const float f = 1.0 - (d2 * d2) / (cr.w * cr.w * cr.w * cr.w);  // (1 - (d/range)^4)
    return dot(cr.rgb, float3(0.2126, 0.7152, 0.0722)) * c * f * f / max(d2, pr.w * pr.w);
}

// The emitters' light at p (irradiance, the game's units): one picked by its weight, a shadow ray toward a point within
// its sphere (stopping short of it: a lamp's own mesh holds it), its light over the odds it was picked. Converges a
// frame at a time with the GI's history and its denoiser, where a ray happening on a small light flickered.
float3 emitter_light(float3 p, float3 n, uint seed) {
    const uint count = min(emitter_head.x, 64u);
    if (count == 0u) return 0.0;
    float total = 0.0;
    for (uint i = 0; i < count; ++i) total += emitter_weight(i, p, n);
    if (!(total > 0.0)) return 0.0;
    const float pick = unit(seed) * total;
    float run = 0.0;
    uint j = count - 1u;
    float wj = 0.0;
    for (uint k = 0; k < count; ++k) {
        const float w = emitter_weight(k, p, n);
        run += w;
        if (w > 0.0 && pick <= run) {
            j = k;
            wj = w;
            break;
        }
    }
    if (!(wj > 0.0)) {
        wj = emitter_weight(j, p, n);
        if (!(wj > 0.0)) return 0.0;
    }
    const float4 pr = emitter_data[j * 2u], cr = emitter_data[j * 2u + 1u];
    const uint s1 = hash(seed ^ 0x5bd1e995u), s2 = hash(s1 + 0x9E3779B9u), s3 = hash(s2 + 0x7F4A7C15u);
    const float3 jitter = (float3(unit(s1), unit(s2), unit(s3)) * 2.0 - 1.0) * (0.5 * pr.w);
    const float3 target = pr.xyz + jitter;
    const float3 v = target - p;
    const float dist = length(v);
    if (!(dist > 1e-3)) return 0.0;
    RayDesc ray;
    ray.Origin = p;
    ray.Direction = v / dist;
    ray.TMin = 0.0;
    ray.TMax = max(dist - pr.w, 0.0);
    if (ray.TMax > 0.0) {
        RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> q;
        q.TraceRayInline(scene, RAY_FLAG_NONE, 0x01, ray);
        RT_PROCEED(q);
        if (q.CommittedStatus() == COMMITTED_TRIANGLE_HIT) return 0.0;
    }
    // E / (wj / total): the picked emitter's light x cos x fade / d^2 is wj x its colour over its luminance
    const float l = dot(cr.rgb, float3(0.2126, 0.7152, 0.0722));
    float3 e = cr.rgb * (total / max(l, 1e-6));
    // a glowing mesh's light in its texture's average colour (a screen's picture; its last mip), not its material's
    // plain colour; a texture the core has not got yet reads all zero: the colour alone then
    const uint texw = emitter_tex[j >> 2u][j & 3u];
    const uint tex = texw & 0x7FFFFFFFu;
    if (tex != 0u && tex <= kMaterialTextures) {
        const float4 m = material_textures[NonUniformResourceIndex(tex - 1u)].SampleLevel(material_sampler, float2(0.5, 0.5), 16.0);
        if (any(m != 0.0) && all(m == m)) {
            // OpenRFG64: a corona's (bit 31): the texture's hue at the light's luminance (its own colour is white: its
            // light came through white beside the blue of the welder's sparks)
            const float ml = dot(saturate(m.rgb), float3(0.2126, 0.7152, 0.0722));
            if ((texw & 0x80000000u) != 0u)
                e *= ml > 1e-4 ? min(saturate(m.rgb) / ml, 8.0) : 1.0;
            else
                e *= saturate(m.rgb);
        }
    }
    // OpenRFG64: toward grey at the same luminance (a blue screen or corona turned the whole room blue)
    e = lerp(e, dot(e, float3(0.2126, 0.7152, 0.0722)), saturate(asfloat(emitter_head.y)));
    return all(isfinite(e)) ? e : 0.0;
}

// OpenRFG (VOM): the emitters' light a point of the fog scatters toward the camera (`to_cam`: from the point toward the
// camera, unit), in the game's units, as emitter_light's irradiance takes them: one emitter picked by its light at p
// (its luminance over d^2, faded toward its range: no cosine, the air has no facing), a shadow ray toward a point of it,
// its light over the odds it was picked, times the scattering's forward peak (Henyey-Greenstein, g the fog's
// anisotropy) over an even scattering's. The welds, the fires, the muzzle flashes and the explosions light the fog.
float emitter_weight_air(uint i, float3 p) {
    const float4 pr = emitter_data[i * 2u], cr = emitter_data[i * 2u + 1u];
    const float3 v = pr.xyz - p;
    const float d2 = dot(v, v);
    if (d2 >= cr.w * cr.w) return 0.0;
    const float f = 1.0 - (d2 * d2) / (cr.w * cr.w * cr.w * cr.w);
    return dot(cr.rgb, float3(0.2126, 0.7152, 0.0722)) * f * f / max(d2, pr.w * pr.w);
}

float3 emitter_light_air(float3 p, float3 to_cam, float g, uint seed) {
    const uint count = min(emitter_head.x, 64u);
    if (count == 0u || !(asfloat(emitter_head.z) > 0.0)) return 0.0;
    float total = 0.0;
    for (uint i = 0; i < count; ++i) total += emitter_weight_air(i, p);
    if (!(total > 0.0)) return 0.0;
    const float pick = unit(seed) * total;
    float run = 0.0;
    uint j = count - 1u;
    for (uint k = 0; k < count; ++k) {
        run += emitter_weight_air(k, p);
        if (pick <= run) {
            j = k;
            break;
        }
    }
    if (!(emitter_weight_air(j, p) > 0.0)) return 0.0;
    const float4 pr = emitter_data[j * 2u], cr = emitter_data[j * 2u + 1u];
    const uint s1 = hash(seed ^ 0x5bd1e995u), s2 = hash(s1 + 0x9E3779B9u), s3 = hash(s2 + 0x7F4A7C15u);
    const float3 target = pr.xyz + (float3(unit(s1), unit(s2), unit(s3)) * 2.0 - 1.0) * (0.5 * pr.w);
    const float3 v = target - p;
    const float dist = length(v);
    if (!(dist > 1e-3)) return 0.0;
    RayDesc ray;
    ray.Origin = p;
    ray.Direction = v / dist;
    ray.TMin = 0.0;
    ray.TMax = max(dist - pr.w, 0.0);
    if (ray.TMax > 0.0) {
        RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> q;
        q.TraceRayInline(scene, RAY_FLAG_NONE, 0x01, ray);
        RT_PROCEED(q);
        if (q.CommittedStatus() == COMMITTED_TRIANGLE_HIT) return 0.0;
    }
    const float l = dot(cr.rgb, float3(0.2126, 0.7152, 0.0722));
    float3 e = cr.rgb * (total / max(l, 1e-6));
    e = lerp(e, dot(e, float3(0.2126, 0.7152, 0.0722)), saturate(asfloat(emitter_head.y)));  // GI.EmitterSaturation
    // the forward peak: the light goes on from the emitter through p, toward the camera when they line up
    const float c = dot(-ray.Direction, to_cam);
    const float ph = (1.0 - g * g) / pow(max(1.0 + g * g - 2.0 * g * c, 1e-4), 1.5);
    return all(isfinite(e)) ? e * (ph * asfloat(emitter_head.z)) : 0.0;  // (z: how much, RFGRT_FOG_LOCALLIGHT)
}
