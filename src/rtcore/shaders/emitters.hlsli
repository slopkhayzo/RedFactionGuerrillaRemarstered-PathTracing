#pragma once
// OpenRFG64: the frame's emitters and their light, for the GI (gi_trace.hlsl) and, OpenRFG (VOM), the volumetric fog
// (fog_inject.hlsl). Its includer has trace_common.hlsli (the scene, hash, unit) first.

// OpenRFG64: the frame's emitters (frame_scene.h Emitter; render/emitters.h): additive particles, coronas, glowing
// meshes. x: how many; then two float4 each: position and radius, light colour and range.
cbuffer Emitters : register(b2) {
    uint4 emitter_head;     // x: the count; y: asfloat, how far their light goes to grey (GI.EmitterSaturation); OpenRFG
                            // (VOM) z: asfloat, how much they light the fog (emitter_light_air: RFGRT_FOG_LOCALLIGHT); w: the
                            // traced lights' count
    float4 emitter_data[128];
    uint4 emitter_tex[16];  // each emitter's texture id + 1 (0: none), four to a row; bit 31: its hue only
    float4 emitter_sky_dome[11];  // (sky_resolve.hlsl's: the sky dome's colours)
    // OpenRFG (VOM): the game's point and spot lights path traced (Lights.PathTraced: frame_scene.h TracedLight), four
    // rows each: position and range; colour and range_start; direction and cos_hotspot; cos_falloff, source_radius,
    // fixture, type (asuint: 1 point, 2 spot)
    float4 traced_light[128];
    // OpenRFG (VOM): x Fog.Bounce, the light of the surfaces around in the fog (fog_inject.hlsl bounce_air); y
    // Fog.LightsSurfaces, the fog's light on the surfaces around (gi_trace.hlsl fog_along), z the fog grid it reads (0, 1;
    // below 0 none); w the least share of a frame's samples in the fog's light from the emitters and the lights
    // (1 / Fog.LightsHistory; 0: as the rest, Fog.History)
    float4 emitter_fog;
};

static const float3 kLum = float3(0.2126, 0.7152, 0.0722);

// OpenRFG (VOM): traced light j's light at p before its shadow, as its light pass gives it (no cosine): its colour, full
// within range_start, linear to nothing at range, times a spot's hot spot (full within cos_hotspot, nothing past
// cos_falloff). `l`: from p toward it (unit), `d` how far.
float3 traced_light_at(uint j, float3 p, out float3 l, out float d) {
    const float4 a = traced_light[j * 4u], b = traced_light[j * 4u + 1u], c = traced_light[j * 4u + 2u], e = traced_light[j * 4u + 3u];
    const float3 v = a.xyz - p;
    d = length(v);
    l = d > 1e-4 ? v / d : float3(0.0, 1.0, 0.0);
    if (!(d < a.w)) return 0.0;
    float k = saturate((a.w - d) / max(a.w - b.w, 1e-3));
    if (asuint(e.w) == 2u) k *= saturate((dot(-l, c.xyz) - e.x) / max(c.w - e.x, 1e-5));
    return b.rgb * k;
}
uint traced_count() { return min(emitter_head.w & 0xFFFFu, 32u); }  // (bits 16-17: RFGRT_LIGHTS_DEBUG, gi_trace.hlsl)

// OpenRFG (VOM) test: the traced lights' light at p facing n without their shadows (RFGRT_LIGHTS_DEBUG 1)
float3 traced_unshadowed(float3 p, float3 n) {
    float3 sum = 0.0;
    for (uint j = 0; j < traced_count(); ++j) {
        float3 l;
        float d;
        const float3 v = traced_light_at(j, p, l, d);
        sum += v * max(dot(n, l), 0.0);
    }
    return sum;
}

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
// OpenRFG (VOM): the traced lights among them (traced_light_at times the cosine), picked the same way.
float traced_weight(uint j, float3 p, float3 n) {
    float3 l;
    float d;
    const float3 v = traced_light_at(j, p, l, d);
    const float c = dot(n, l);
    return c > 0.0 ? dot(v, kLum) * c : 0.0;
}

float3 emitter_light(float3 p, float3 n, uint seed) {
    const uint count = min(emitter_head.x, 64u), lights = traced_count();
    if (count + lights == 0u) return 0.0;
    float total = 0.0;
    for (uint i = 0; i < count; ++i) total += emitter_weight(i, p, n);
    for (uint i2 = 0; i2 < lights; ++i2) total += traced_weight(i2, p, n);
    if (!(total > 0.0)) return 0.0;
    const float pick = unit(seed) * total;
    float run = 0.0;
    uint j = 0xFFFFFFFFu;
    float wj = 0.0;
    for (uint k = 0; k < count + lights && j == 0xFFFFFFFFu; ++k) {
        const float w = k < count ? emitter_weight(k, p, n) : traced_weight(k - count, p, n);
        run += w;
        if (w > 0.0 && pick <= run) {
            j = k;
            wj = w;
        }
    }
    if (j == 0xFFFFFFFFu) return 0.0;
    const uint s1 = hash(seed ^ 0x5bd1e995u), s2 = hash(s1 + 0x9E3779B9u), s3 = hash(s2 + 0x7F4A7C15u);
    const float3 rnd = float3(unit(s1), unit(s2), unit(s3)) * 2.0 - 1.0;
    if (j >= count) {  // OpenRFG (VOM): a traced light: toward a point of its source, short of its fixture
        const uint t = j - count;
        const float4 a = traced_light[t * 4u], e = traced_light[t * 4u + 3u];
        float3 l;
        float d;
        const float3 v = traced_light_at(t, p, l, d);
        const float3 target = a.xyz + rnd * e.y;
        const float3 tv = target - p;
        const float dist = length(tv);
        if (!(dist > 1e-3)) return 0.0;
        RayDesc ray;
        ray.Origin = p;
        ray.Direction = tv / dist;
        ray.TMin = 0.0;
        ray.TMax = max(dist - max(e.z, e.y), 0.0);
        if (ray.TMax > 0.0) {
            RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> q;
            q.TraceRayInline(scene, RAY_FLAG_NONE, 0x01, ray);
            RT_PROCEED(q);
            if (q.CommittedStatus() == COMMITTED_TRIANGLE_HIT) return 0.0;
        }
        // its light x cos over the odds it was picked (wj / total; wj is its luminance x cos)
        const float3 lit = v * (total / max(dot(v, kLum), 1e-6));
        return all(isfinite(lit)) ? lit : 0.0;
    }
    const float4 pr = emitter_data[j * 2u], cr = emitter_data[j * 2u + 1u];
    const float3 jitter = rnd * (0.5 * pr.w);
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
    const float l = dot(cr.rgb, kLum);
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
            const float ml = dot(saturate(m.rgb), kLum);
            if ((texw & 0x80000000u) != 0u)
                e *= ml > 1e-4 ? min(saturate(m.rgb) / ml, 8.0) : 1.0;
            else
                e *= saturate(m.rgb);
        }
    }
    // OpenRFG64: toward grey at the same luminance (a blue screen or corona turned the whole room blue)
    e = lerp(e, dot(e, kLum), saturate(asfloat(emitter_head.y)));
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
    const uint count = min(emitter_head.x, 64u), lights = traced_count();
    if (count + lights == 0u || !(asfloat(emitter_head.z) > 0.0)) return 0.0;
    float total = 0.0;
    float3 l;
    float d;
    for (uint i = 0; i < count; ++i) total += emitter_weight_air(i, p);
    for (uint i2 = 0; i2 < lights; ++i2) total += dot(traced_light_at(i2, p, l, d), kLum);  // OpenRFG (VOM): the lights
    if (!(total > 0.0)) return 0.0;
    const float pick = unit(seed) * total;
    float run = 0.0;
    uint j = 0xFFFFFFFFu;
    for (uint k = 0; k < count + lights && j == 0xFFFFFFFFu; ++k) {
        const float w = k < count ? emitter_weight_air(k, p) : dot(traced_light_at(k - count, p, l, d), kLum);
        run += w;
        if (w > 0.0 && pick <= run) j = k;
    }
    if (j == 0xFFFFFFFFu) return 0.0;
    const uint s1 = hash(seed ^ 0x5bd1e995u), s2 = hash(s1 + 0x9E3779B9u), s3 = hash(s2 + 0x7F4A7C15u);
    const float3 rnd = float3(unit(s1), unit(s2), unit(s3)) * 2.0 - 1.0;
    float3 target, e;
    float shortOf;
    if (j >= count) {  // OpenRFG (VOM): a traced light (a headlight's beam, a lamp's glow in the fog)
        const uint t = j - count;
        const float4 a = traced_light[t * 4u], f = traced_light[t * 4u + 3u];
        const float3 v = traced_light_at(t, p, l, d);
        target = a.xyz + rnd * f.y;
        shortOf = max(f.z, f.y);
        e = v * (total / max(dot(v, kLum), 1e-6));
    } else {
        const float4 pr = emitter_data[j * 2u], cr = emitter_data[j * 2u + 1u];
        target = pr.xyz + rnd * (0.5 * pr.w);
        shortOf = pr.w;
        e = cr.rgb * (total / max(dot(cr.rgb, kLum), 1e-6));
        e = lerp(e, dot(e, kLum), saturate(asfloat(emitter_head.y)));  // GI.EmitterSaturation
    }
    const float3 v = target - p;
    const float dist = length(v);
    if (!(dist > 1e-3)) return 0.0;
    RayDesc ray;
    ray.Origin = p;
    ray.Direction = v / dist;
    ray.TMin = 0.0;
    ray.TMax = max(dist - shortOf, 0.0);
    if (ray.TMax > 0.0) {
        RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> q;
        q.TraceRayInline(scene, RAY_FLAG_NONE, 0x01, ray);
        RT_PROCEED(q);
        if (q.CommittedStatus() == COMMITTED_TRIANGLE_HIT) return 0.0;
    }
    // the forward peak: the light goes on from its source through p, toward the camera when they line up
    const float c = dot(-ray.Direction, to_cam);
    const float ph = (1.0 - g * g) / pow(max(1.0 + g * g - 2.0 * g * c, 1e-4), 1.5);
    return all(isfinite(e)) ? e * (ph * asfloat(emitter_head.z)) : 0.0;  // (z: how much, RFGRT_FOG_LOCALLIGHT)
}
