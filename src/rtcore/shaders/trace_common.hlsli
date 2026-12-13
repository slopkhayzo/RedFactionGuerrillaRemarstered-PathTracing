// What the path tracer's passes share (gi_trace.hlsl, reflect_trace.hlsl): the frame's scene and textures, the camera,
// each pixel's surface from the game's depth, and the light leaving a surface a ray hits.

#define RT_INSTANCE_TABLE instances  // (rt_query.hlsli: which glass geometries are translucent)
// OpenRFG64: alpha-tested materials let rays through their holes (materials.hlsli rtq_solid_at)
#define RTQ_SOLID(q) rtq_solid_at(q.CandidateInstanceID(), q.CandidateGeometryIndex(), q.CandidatePrimitiveIndex(), \
                                  q.CandidateTriangleBarycentrics())
#include "rt_query.hlsli"
RaytracingAccelerationStructure scene : register(t5);
// per InstanceID: x the page (bits 0-7) and the translucent glass geometries (bits 8-31: geometry g at bit 8 + g; tlas.cpp),
// positions, indices (bit 31: 16-bit), table
StructuredBuffer<uint4> instances : register(t6);
#include "materials.hlsli"  // OpenRFG64: pages, materials, their textures, index_at, rtq_solid_at
Texture2D<float> depth : register(t0);
Texture2D<float4> radiance : register(t1);   // the game's lit colour of the previous frame (its units), the opaque scene
Texture2D<float> prev_depth : register(t2);  // that frame's depth
#ifndef TRACE_NO_TRACED  // (the fog's passes have their own u0)
RWTexture2D<float4> traced : register(u0);
#endif

cbuffer Frame : register(b0) {
    float4 cam_right;     // xyz: camera axes and position (render-offset space)
    float4 cam_up;
    float4 cam_forward;
    float4 cam_origin;
    float4 proj;          // P00, P11, P22, P32 of the game's projection
    float4 range;         // x: the main scene's depth range end
    float4 sun;           // xyz: toward the sun; w: 1 when there is a sun
    uint2 size;
    float tolerance;
    uint flags;           // 2: reversed depth; 16: the previous frame's lit colour and depth are there; 256: the screens'
                          // picture quads are in the TLAS (screens_along)
    uint4 shadow;         // w: frame
    float4 reproject[4];  // render-offset space now -> the previous frame's clip space (row-vector)
    float4 prev;          // the previous frame's P22, P32, depth range end
    float4 ambient;       // the game's ambient colour (the sky above), in its shaders' units
    float4 back_ambient;  // below the horizon
    float4 sun_color;     // the sun's light colour, the same units
    float4 gi;            // GI: rays a pixel, their length (m), the albedo of what they hit, max frames averaged;
                          // reflections: the lobe's exponent, the rays' length, the albedo, max frames
    float4 gi2;           // x: the bounced light's scale (GI.Bounce), y: the sky's as a light (GI.Sky), z: the least
                          // albedo sunlit surfaces bounce the sun with (GI.SunBounceAlbedo; 0: as drawn; bounce_scale),
                          // w: the least albedo surfaces in shade pass their light on with (GI.ShadeBounceAlbedo)
    float4 world;         // xyz: the render offset (render-offset space + it = the world); w: 1 with the radiance cache
    float4 sky_probe;     // x: 1 with the drawn sky; y: the cosine of the angle about the sun it leaves out; z: GI.SkyDrawn;
                          // w: the tangent of the sun's angular radius (Shadows.SunAngle)
    // the volumetric fog (fog_common.hlsli)
    float4 fog;           // the game's fog: its density a, height falloff b, start c; w: the share of the fog kept within
                          // its start (Fog.Near; 0 the game's: none)
    float4 fog_color;     // rgb: the game's fogColor; w: the sun's share of the fog's light (Fog.SunShare)
    float4 fog2;          // x: the scattering's anisotropy (Fog.Anisotropy); y, z: the froxel grid's near and far depth (m);
                          // w: its slices
    float4 fog3;          // x, y: froxels across the screen; z: 1 when the previous frame's grid is there; w: the most
                          // frames each froxel's light is averaged over (Fog.History)
    float4 glass;         // the clear glass's reflections (glass_light.hlsl): x its reflectance at normal incidence
                          // (Reflections.GlassReflectance), y 1 when they are on (Reflections.Glass)
    float4 probe;         // xy: where the probe aims (probe.hlsl), fractions of the screen (Test.ProbePixel); OpenRFG64:
                          // z the indoor dust's extinction per metre (Fog.IndoorDust), w its brightness (fog_integrate)
    float4 terrain;       // rgb: the albedo of a surface whose material is not known, the terrain (GI.TerrainAlbedo); w:
                          // GI.Clamp (ray_clamp)
    float4 upscale;       // DLSS (dlss.h): xy the GI's render size (0: the frame's), zw the sample's offset from each of its
                          // pixels' centres (its pixels, y down); gi_size, gi_source
    float4 fog4;          // the volumetric fog: x the rays from each froxel a frame (Fog.Rays), y 1 when the froxels' light
                          // is smoothed across the screen before it is summed (Fog.Filter), z 1 when it is written in front
                          // of the clear glass too (fog_apply.hlsl; the glass's reflections are then left unfaded), w 1
                          // when the froxels' points behind the scene's surfaces are left out (Fog.Walls, fog_inject.hlsl)
    float4 cloud;         // the game's cloud shadows (frame_scene.h): xy the scale from a point's x and z to the cloud
                          // texture's uv, zw its offset (the scroll)
    float4 cloud2;        // x, y: the shadow's scale and bias; z: the cloud texture's id + 1 (asuint; 0 none); w: OpenRFG64
                          // Fog.SkyHaze's far plane (m; 0 off: fog_apply.hlsl, sky_resolve.hlsl hazed)
};

static const float PI = 3.14159265;

// OpenRFG64 GI.Clamp (terrain.w): the radiance one GI or reflection ray brings back, scaled down to at most this
// luminance (0: as traced). A small bright emitter met by one ray in thousands lit its pixel for a frame: fireflies the
// denoiser smeared into flicker, and the eye's adaptation followed them.
// OpenRFG (VOM): by its brightest channel, not its luminance: a saturated colour's (Mars' red ground's) red passed a
// luminance of GI.Clamp at several times that, so a red feedback loop could climb that far before being stopped.
float3 ray_clamp(float3 l) {
    if (!all(isfinite(l))) return float3(0.0, 0.0, 0.0);
    const float top = max(l.r, max(l.g, l.b));
    return terrain.w > 0.0 && top > terrain.w ? l * (terrain.w / top) : l;
}

// The game's fog's transmittance from the camera to a point v away from it (render-offset space, y up; fog_common.hlsli):
// the game's leaves out the fog within its start (its first fog.z of optical depth: 15 to 30 m of its daytime fog), of
// which the share fog.w stays (Fog.Near: 0 the game's, 1 the fog from the camera on). 1 without the fog's constants
// (Fog.Enabled=0).
float fog_transmittance(float3 v) {
    const float d = length(v);
    const float x = fog.y * v.y;
    const float h = (abs(v.y) > 0.01 && abs(x) > 1e-6) ? (1.0 - exp(-x)) / x : 1.0;
    const float tau = h * fog.x * d;
    return exp2(-(max(tau - fog.z, 0.0) + fog.w * min(tau, fog.z)));
}

float3 view_ray(int2 p) {
    const float2 ndc = float2((p.x + 0.5) / size.x * 2.0 - 1.0, 1.0 - (p.y + 0.5) / size.y * 2.0);
    return (ndc.x / proj.x) * cam_right.xyz + (ndc.y / proj.y) * cam_up.xyz + cam_forward.xyz;
}

bool position_at(int2 p, out float3 pos) {
    pos = 0;
    if (any(p < 0) || any(p >= int2(size))) return false;
    const float d = depth[uint2(p)] / range.x;
    const bool reversed = (flags & 2) != 0;
    if (reversed ? d <= 0.0 : d >= 1.0) return false;
    pos = cam_origin.xyz + view_ray(p) * (proj.w / (d - proj.z));
    return true;
}

// A pixel's surface: its position, and its normal from the neighbouring depths (the side with the smaller step), facing
// the camera. False for the sky and the landmark layer.
bool surface_at(int2 px, out float3 p, out float3 n) {
    n = float3(0, 1, 0);
    if (!position_at(px, p)) return false;
    float3 l, r, u, d;
    const bool hl = position_at(px + int2(-1, 0), l), hr = position_at(px + int2(1, 0), r);
    const bool hu = position_at(px + int2(0, -1), u), hd = position_at(px + int2(0, 1), d);
    const float3 dx = (hr && (!hl || length(r - p) < length(p - l))) ? r - p : (hl ? p - l : float3(1, 0, 0));
    const float3 dy = (hd && (!hu || length(d - p) < length(p - u))) ? d - p : (hu ? p - u : float3(0, 0, 1));
    n = normalize(cross(dy, dx));
    if (dot(n, cam_origin.xyz - p) < 0.0) n = -n;
    return true;
}

// The GI's size: the frame's, or with DLSS upscaling (a mode below DLAA) its render size, the top-left part of the
// GI's textures.
uint2 gi_size() { return upscale.x > 0.0 ? uint2(upscale.xy) : size; }

// The frame's pixel a GI pixel traces from: itself, or with DLSS upscaling the one under the pixel's jittered point
// (rr_guides.hlsl picks the same).
int2 gi_source(uint2 q) {
    if (upscale.x <= 0.0) return int2(q);
    const float2 at = (float2(q) + 0.5 + upscale.zw) * (float2(size) / upscale.xy);
    return clamp(int2(floor(at)), int2(0, 0), int2(size) - 1);
}

uint hash(uint x) {  // lowbias32
    x ^= x >> 16;
    x *= 0x7feb352dU;
    x ^= x >> 15;
    x *= 0x846ca68bU;
    x ^= x >> 16;
    return x;
}

float unit(uint h) { return float(h & 0xFFFFFFu) / 16777216.0; }

#include "radiance_cache.hlsli"
#include "sky_probe.hlsli"

// The sky's radiance along dir: the sky the game draws there (sky_probe.hlsli, GI.SkyDrawn), else its ambient colour over
// the upper hemisphere (an open upward surface gets exactly it), fading to the back ambient below the horizon, over pi.
float3 sky_radiance(float3 dir) {
    return sky_drawn(dir, (dir.y >= 0.0 ? ambient.rgb : lerp(back_ambient.rgb, ambient.rgb, saturate(1.0 + dir.y))) / PI, ambient.rgb / PI);
}

// A cosine-weighted direction about n, from two uniform numbers.
float3 cosine_dir(float3 n, float u1, float u2) {
    const float3 tn = normalize(abs(n.y) < 0.99 ? cross(n, float3(0, 1, 0)) : cross(n, float3(1, 0, 0)));
    const float3 bn = cross(n, tn);
    const float rr = sqrt(u1), phi = 6.2831853 * u2;
    return normalize(tn * (rr * cos(phi)) + bn * (rr * sin(phi)) + n * sqrt(max(1.0 - u1, 0.0)));
}

// The light leaving a hit toward the ray's origin, taken from what the game drew there in the previous frame: the
// hit reprojected into that frame, where its depth agrees (otherwise the game did not see it there: false). The game's
// colour is albedo times the irradiance in its units, so the radiance is that colour over pi (the sky's is the ambient
// over pi): its sun, local lights, ambient (this GI: a bounce more each frame) and glow come with it.
// OpenRFG64: with the depths' tolerance (`rel` of the distance, at least `least` m) and `edge`: 1 inside the screen, down
// to 0 at its border over its last 5 % (for a mirror to fade from what the game drew to its own shading there, rather
// than switch: what it reflected popped in and out as it crossed the screen's edge).
bool seen_radiance_at(float3 hp, float rel, float least, out float3 L, out float edge) {
    L = 0;
    edge = 0.0;
    if ((flags & 16) == 0) return false;
    const float4 c = hp.x * reproject[0] + hp.y * reproject[1] + hp.z * reproject[2] + reproject[3];
    if (c.w <= 1e-3) return false;
    const float2 ndc = c.xy / c.w;
    const float2 pix = float2((ndc.x + 1.0) * 0.5 * size.x, (1.0 - ndc.y) * 0.5 * size.y);
    if (any(pix < 0.0) || any(pix >= float2(size))) return false;
    const uint2 q = uint2(pix);
    const bool reversed = (flags & 2) != 0;
    const float pd = prev_depth[q] / prev.z;
    if (reversed ? pd <= 0.0 : pd >= 1.0) return false;
    const float pz = prev.y / (pd - prev.x);
    if (abs(pz - c.w) > max(c.w * rel, least)) return false;
    const float2 border = min(pix, float2(size) - pix);
    edge = saturate(min(border.x, border.y) / (0.05 * float(size.y)));
    // OpenRFG64: a pixel not finite (the game's colour around a focus change or a resize) is not seen: taken in, it went
    // on into the radiance cache, the GI's history and Ray Reconstruction's, tinting the light for good
    const float3 c3 = radiance[q].rgb;
    if (!all(isfinite(c3))) return false;
    L = clamp(c3, 0.0, 1024.0) / PI;
    return true;
}

bool seen_radiance(float3 hp, out float3 L) {
    float edge;
    return seen_radiance_at(hp, 0.02, 0.1, L, edge);
}

// OpenRFG64: the sky as a mirror shows it along dir (the game's units over pi): the sky the game drew there in the
// previous frame where dir is on screen and that frame showed sky there (its clouds sharp), faded over the screen's last
// 10 % into the drawn sky's map (sky_probe.hlsli sky_map, bilinear), both as the game drew them: a mirror shows the sky's
// own colour, not GI.SkyDrawn's (its ambient's brightness or hue: a window showed a pale lilac sky under a purple one).
// Without the drawn sky: the GI's (sky_radiance).
float3 sky_mirror(float3 dir) {
    const float4 mean = sky_value[kSkyTexels];
    if (sky_probe.x == 0.0 || dir.y < 0.0 || mean.a == 0.0) return sky_radiance(dir);
    const float3 mapped = sky_map(dir, mean.rgb);
    if ((flags & 16) == 0) return mapped;
    const float3 far = cam_origin.xyz + dir * 1.0e5;
    const float4 c = far.x * reproject[0] + far.y * reproject[1] + far.z * reproject[2] + reproject[3];
    if (c.w <= 1e-3) return mapped;
    const float2 ndc = c.xy / c.w;
    const float edge = saturate((1.0 - max(abs(ndc.x), abs(ndc.y))) / 0.1);
    if (edge <= 0.0) return mapped;
    const uint2 q = min(uint2(float2((ndc.x + 1.0) * 0.5 * size.x, (1.0 - ndc.y) * 0.5 * size.y)), size - 1u);
    const float pd = prev_depth[q] / prev.z;
    if (!((flags & 2) != 0 ? pd <= 0.0 : pd >= 1.0)) return mapped;  // a surface there: not the sky
    const float3 c3 = radiance[q].rgb;
    if (!all(isfinite(c3))) return mapped;
    return lerp(mapped, clamp(c3, 0.0, 1024.0) / PI, edge);
}

// The frame's particles that give light (GI.ScreenLight: the screens' particles; the core's tlas.h ScreenQuads), two a quad: its
// bitmap's rectangle (u0 v0 u1 v1), then its colour x alpha x GI.ScreenLight and its bitmap's id + 1 (w's bits; 0 none). Their
// quads are in the TLAS in mask 0x04 alone, non-opaque: no other ray meets them.
StructuredBuffer<float4> screen_data : register(t8);
static const uint kMaxScreenCrossings = 32;

// The light of those particles along a ray from o along d, up to tmax (where it hits a surface): each quad it crosses adds
// what the game draws there, min(its bitmap's colour x the bitmap's alpha x its colour, 1) (the particles' pixel shader,
// without the sun's and the ambient's share), as radiance (over pi, the core's units; frame_scene.h ScreenQuad). They add up
// in any order, and stop nothing. The bitmap is read two mips down (the light of a screen's picture, not its pixels).
float3 screens_along(float3 o, float3 d, float tmax) {
    if ((flags & 256u) == 0u) return 0.0;
    RayDesc ray;
    ray.Origin = o;
    ray.Direction = d;
    ray.TMin = 0.0;
    ray.TMax = tmax;
    RayQuery<RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> q;
    q.TraceRayInline(scene, RAY_FLAG_NONE, 0x04, ray);
    float3 L = 0.0;
    uint crossings = 0;
    while (q.Proceed()) {
        if (q.CandidateType() != CANDIDATE_NON_OPAQUE_TRIANGLE) continue;
        const uint p = q.CandidatePrimitiveIndex();
        const uint e = p >> 1;
        // where across the quad: its corners (u, v) 0 (0, 0), 1 (1, 0), 2 (0, 1), 3 (1, 1); triangle 0 is corners 0 1 2,
        // triangle 1 corners 2 1 3 (the barycentrics weigh the second and the third)
        const float2 b = q.CandidateTriangleBarycentrics();
        const float2 uv = (p & 1u) == 0u ? b : float2(b.x + b.y, 1.0 - b.x);
        const float4 rect = screen_data[e * 2u];
        const float4 c = screen_data[e * 2u + 1u];
        const uint tex = asuint(c.w);
        float4 t = float4(1.0, 1.0, 1.0, 1.0);
        if (tex != 0u && tex <= kMaterialTextures)
            t = material_textures[NonUniformResourceIndex(tex - 1u)].SampleLevel(material_sampler, lerp(rect.xy, rect.zw, uv), 2.0);
        L += min(t.rgb * t.a * c.rgb, 1.0);
        if (++crossings >= kMaxScreenCrossings) {
            q.Abort();
            break;
        }
    }
    return L / PI;
}

// How much of the light from direction d gets to o: 0 behind anything opaque, the translucent glass's share for each
// pane crossed (RT_THROUGH, smooth).
float light_through(float3 o, float3 d) {
    RayDesc ray;
    ray.Origin = o;
    ray.Direction = d;
    ray.TMin = 0.0;
    ray.TMax = 5000.0;
    RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> q;
    q.TraceRayInline(scene, RAY_FLAG_NONE, 0x01, ray);
    float through = 1.0;
    RT_THROUGH(q, through);
    return through;
}

bool lit_toward(float3 o, float3 d) {
    RayDesc ray;
    ray.Origin = o;
    ray.Direction = d;
    ray.TMin = 0.0;
    ray.TMax = 5000.0;
    RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> q;
    q.TraceRayInline(scene, RAY_FLAG_NONE, 0x01, ray);
    RT_PROCEED(q);
    return q.CommittedStatus() != COMMITTED_TRIANGLE_HIT;
}


// A submesh's geometry table (scene.cpp add_mesh): a header (its texture coordinates' offset from its positions, all bits
// set without; its mesh's material slot), then per BLAS geometry its first index and its material map entry.
// The hit triangle's normal in world space, facing where the ray came from; -dir when the instance has no geometry.
float3 hit_normal(uint instance, uint geometry, uint primitive, float3x4 to_world, float3 dir) {
    const uint4 g = instances[instance];
    const uint page = g.x & 0xFFu;
    if (page >= 64u) return -dir;
    const uint first = pages[NonUniformResourceIndex(page)].Load(g.w + 8 + geometry * 8);  // (after the header)
    const bool short_indices = (g.z & 0x80000000u) != 0;
    const uint ibase = g.z & 0x7FFFFFFFu;
    const uint k = first + primitive * 3;
    const uint i0 = index_at(page, ibase, short_indices, k), i1 = index_at(page, ibase, short_indices, k + 1),
               i2 = index_at(page, ibase, short_indices, k + 2);
    const float3 v0 = asfloat(pages[NonUniformResourceIndex(page)].Load3(g.y + i0 * 12));
    const float3 v1 = asfloat(pages[NonUniformResourceIndex(page)].Load3(g.y + i1 * 12));
    const float3 v2 = asfloat(pages[NonUniformResourceIndex(page)].Load3(g.y + i2 * 12));
    // the edges in the world first: right under any scale (a normal would need the inverse transpose)
    const float3x3 m = (float3x3)to_world;
    float3 n = cross(mul(m, v1 - v0), mul(m, v2 - v0));
    if (dot(n, n) < 1e-20) return -dir;
    n = normalize(n);
    return dot(n, dir) < 0.0 ? n : -n;
}

// What a ray hit, for its light: the triangle's normal facing where the ray came from, the material's albedo there (its
// diffuse map at the hit's texture coordinates times its colour; gi.z, a plain grey, where the mesh has no texture
// coordinates, its material is not known or has no texture) and its self-illumination.
struct Surface {
    float3 n;
    float3 albedo;
    float3 mean;  // the material's mean albedo (its texture's last mip times its colour; the albedo without a texture)
    float glow;
    bool emit;   // OpenRFG64: an emitter (kMaterialEmitter, the material's x bit 30): glow is the light it gives off
    bool known;  // its material is known (the plugin sent it; not the terrain's, which draws without a material map)
};

// `bary`: the hit's barycentrics (CommittedTriangleBarycentrics); `width`: the ray's footprint there (m), for the
// texture's level of detail (ray cones: Akenine-Moller et al. 2021, "Improved Shader and Texture Level of Detail Using
// Ray Cones": half the log2 of the triangle's texel area over its world area, plus the log2 of the footprint over the
// cosine of the hit).
Surface hit_surface(uint instance, uint geometry, uint primitive, float2 bary, float3x4 to_world, float3 dir, float width) {
    Surface s;
    s.n = -dir;
    s.albedo = gi.z;
    s.mean = gi.z;
    s.glow = 0.0;
    s.emit = false;
    s.known = false;
    const uint4 g = instances[instance];
    const uint page = g.x & 0xFFu;
    if (page >= 64u) return s;
    const uint2 head = pages[NonUniformResourceIndex(page)].Load2(g.w);
    const uint2 geo = pages[NonUniformResourceIndex(page)].Load2(g.w + 8 + geometry * 8);  // first index, material entry
    const bool short_indices = (g.z & 0x80000000u) != 0;
    const uint ibase = g.z & 0x7FFFFFFFu;
    const uint k = geo.x + primitive * 3;
    const uint i0 = index_at(page, ibase, short_indices, k), i1 = index_at(page, ibase, short_indices, k + 1),
               i2 = index_at(page, ibase, short_indices, k + 2);
    const float3 v0 = asfloat(pages[NonUniformResourceIndex(page)].Load3(g.y + i0 * 12));
    const float3 v1 = asfloat(pages[NonUniformResourceIndex(page)].Load3(g.y + i1 * 12));
    const float3 v2 = asfloat(pages[NonUniformResourceIndex(page)].Load3(g.y + i2 * 12));
    const float3x3 m = (float3x3)to_world;
    float3 n = cross(mul(m, v1 - v0), mul(m, v2 - v0));
    const float area2 = length(n);  // twice the triangle's area in the world
    if (!(area2 > 1e-10)) return s;
    n /= area2;
    s.n = dot(n, dir) < 0.0 ? n : -n;
    if (head.y >= kMaterialSlots || geo.y >= kMaterialEntries) return s;
    const uint4 mat = materials[head.y * kMaterialEntries + geo.y];
    if ((mat.x & 0x80000000u) == 0u) {  // not known: the terrain (its own shader), what has no material yet
        s.albedo = terrain.rgb;
        s.mean = terrain.rgb;
        return s;
    }
    // OpenRFG64: the terrain's baked colour map (bit 29, kMaterialTerrain): still the terrain (not known: GI.TerrainAlbedo
    // and the radiance cache's light, as the game draws it), its texture only the detail over that (below)
    const bool ground = (mat.x & 0x20000000u) != 0u;
    s.known = !ground;
    if (ground) {
        s.albedo = terrain.rgb;
        s.mean = terrain.rgb;
    }
    s.glow = f16tof32(mat.w >> 16);
    s.emit = (mat.x & 0x40000000u) != 0u;
    const uint tex = mat.x & 0xFFFFu;
    if (tex == 0u || tex > kMaterialTextures || head.x == 0xFFFFFFFFu) return s;
    const float2 tiling = float2(f16tof32(mat.y & 0xFFFFu), f16tof32(mat.y >> 16));
    const float3 color = float3(f16tof32(mat.z & 0xFFFFu), f16tof32(mat.z >> 16), f16tof32(mat.w & 0xFFFFu));
    const uint uvBase = g.y + uv_offset(head.x), uvStride = uv_stride(head.x);
    const float2 t0 = asfloat(pages[NonUniformResourceIndex(page)].Load2(uvBase + i0 * uvStride)) * tiling;
    const float2 t1 = asfloat(pages[NonUniformResourceIndex(page)].Load2(uvBase + i1 * uvStride)) * tiling;
    const float2 t2 = asfloat(pages[NonUniformResourceIndex(page)].Load2(uvBase + i2 * uvStride)) * tiling;
    const float2 uv = t0 + bary.x * (t1 - t0) + bary.y * (t2 - t0);
    uint w, h, levels;
    material_textures[NonUniformResourceIndex(tex - 1u)].GetDimensions(0, w, h, levels);
    const float2 d1 = t1 - t0, d2 = t2 - t0;
    const float texels2 = abs(d1.x * d2.y - d1.y * d2.x) * float(w) * float(h);  // twice its area in texels
    float lod = 0.5 * log2(max(texels2, 1e-12) / area2) + log2(max(width, 1e-5) / max(abs(dot(n, dir)), 0.05));
    lod = clamp(lod, 0.0, float(levels) - 1.0);
    const float4 texel = material_textures[NonUniformResourceIndex(tex - 1u)].SampleLevel(material_sampler, uv, lod);
    const float3 a = texel.rgb * color;
    const float3 meanTexel =
        material_textures[NonUniformResourceIndex(tex - 1u)].SampleLevel(material_sampler, uv, float(levels) - 1.0).rgb * color;
    if (ground) {  // the texel over the map's mean: the ground's light and dark patches, roads and tracks, at its own level
        const float3 detail = clamp(a / max(meanTexel, 0.02), 0.0, 3.0);
        if (all(detail == detail)) s.albedo = saturate(terrain.rgb * detail);
        return s;
    }
    if (all(a == a)) s.albedo = saturate(a);
    s.mean = all(meanTexel == meanTexel) ? saturate(meanTexel) : s.albedo;
    return s;
}

// The light a diffuse surface sends back under irradiance `e` (the game's units): the game lights a self-illuminated
// material toward albedo x 4 instead of its ambient (rfg-standard: lerp(ambient light, 4, Self_Illumination)), here
// toward it instead of all of its light.
// OpenRFG64: an emitter (a lamp, a screen: GI.Emissive) gives off its albedo times its glow over pi on top of what it
// sends back of its light.
// OpenRFG (VOM): the smooth normal of the surface a pixel shows (`p` from the depth, `n` its flat normal facing the
// camera), the normal the game shades it with, but its normal maps: the camera's ray to p meets a triangle there, of a
// mesh with vertex normals (kMeshNormals: the texture coordinates' stream at a 12-byte stride, uv_stride), and they are
// interpolated over it and turned into the world. False, `ns` the flat normal: nothing met at p, a mesh without them, or
// one that turns more than about 75 degrees from the flat normal (not this surface's). The GI's rays go round it, so
// that a low-poly mesh's polygons do not show in the indirect light (each one's rays went round its own flat normal).
bool smooth_normal_at(float3 p, float3 n, out float3 ns) {
    ns = n;
    const float3 v = p - cam_origin.xyz;
    const float dist = length(v);
    if (!(dist > 1e-3)) return false;
    const float tol = max(0.05, 0.01 * dist);
    RayDesc ray;
    ray.Origin = cam_origin.xyz;
    ray.Direction = v / dist;
    ray.TMin = 0.0;
    ray.TMax = dist + tol;
    RayQuery<RAY_FLAG_NONE> q;
    q.TraceRayInline(scene, RAY_FLAG_NONE, 0x01, ray);
    RT_PROCEED(q);
    if (q.CommittedStatus() != COMMITTED_TRIANGLE_HIT || abs(q.CommittedRayT() - dist) > tol) return false;
    const uint4 g = instances[q.CommittedInstanceID()];
    const uint page = g.x & 0xFFu;
    if (page >= 64u) return false;
    const uint2 head = pages[NonUniformResourceIndex(page)].Load2(g.w);
    if (head.x == 0xFFFFFFFFu || (head.x & 3u) == 0u) return false;
    const uint2 geo = pages[NonUniformResourceIndex(page)].Load2(g.w + 8 + q.CommittedGeometryIndex() * 8);
    const bool short_indices = (g.z & 0x80000000u) != 0;
    const uint ibase = g.z & 0x7FFFFFFFu;
    const uint k = geo.x + q.CommittedPrimitiveIndex() * 3;
    const uint i0 = index_at(page, ibase, short_indices, k), i1 = index_at(page, ibase, short_indices, k + 1),
               i2 = index_at(page, ibase, short_indices, k + 2);
    uint c0, c1, c2;
    if ((head.x & 1u) != 0u) {  // a mesh's own
        const uint nBase = g.y + uv_offset(head.x) + 8;
        c0 = pages[NonUniformResourceIndex(page)].Load(nBase + i0 * 12);
        c1 = pages[NonUniformResourceIndex(page)].Load(nBase + i1 * 12);
        c2 = pages[NonUniformResourceIndex(page)].Load(nBase + i2 * 12);
    } else {
#ifdef RT_POSED_NORMALS
        // OpenRFG (VOM): a skinned mesh's (bit 1): this instance's, posed this frame (skin.hlsl; gi_trace.hlsl posed_table)
        if ((flags & 512u) == 0u) return false;
        const uint at = posed_table.Load(q.CommittedInstanceID() * 4);
        if (at == 0u) return false;
        c0 = posed_normals.Load((at - 1u + i0) * 4);
        c1 = posed_normals.Load((at - 1u + i1) * 4);
        c2 = posed_normals.Load((at - 1u + i2) * 4);
#else
        return false;
#endif
    }
    const float3 n0 = float3(c0 & 0xFFu, (c0 >> 8) & 0xFFu, (c0 >> 16) & 0xFFu) / 127.5 - 1.0;
    const float3 n1 = float3(c1 & 0xFFu, (c1 >> 8) & 0xFFu, (c1 >> 16) & 0xFFu) / 127.5 - 1.0;
    const float3 n2 = float3(c2 & 0xFFu, (c2 >> 8) & 0xFFu, (c2 >> 16) & 0xFFu) / 127.5 - 1.0;
    const float2 bary = q.CommittedTriangleBarycentrics();
    const float3 nl = n0 + bary.x * (n1 - n0) + bary.y * (n2 - n0);
    float3 nw = mul((float3x3)q.CommittedObjectToWorld3x4(), nl);
    const float len = length(nw);
    if (!(len > 1e-4)) return false;
    nw /= len;
    if (dot(nw, n) < 0.0) nw = -nw;  // the side the camera sees (a two-sided surface, the other winding)
    if (dot(nw, n) < 0.25) return false;
    ns = nw;
    return true;
}

float3 surface_radiance(Surface s, float3 e) {
    if (s.emit) return s.albedo / PI * (e + s.glow);
    return s.albedo / PI * lerp(e, float3(4.0, 4.0, 4.0), saturate(s.glow));
}

// The share of the sun the game's cloud shadows leave at p (GI.CloudShadows; frame_scene.h): their texture's alpha laid
// straight down, shadowing saturate(saturate(alpha + bias) scale) as the game's CLB projector does; 1 without them. For
// the sunlight the GI's hits, the fog and the glass get: the direct sunlight has them from the game's ClbTexture.
float cloud_vis(float3 p) {
    const uint tex = asuint(cloud2.z);
    if (tex == 0u || tex > kMaterialTextures) return 1.0;
    const float2 uv = float2(p.x * cloud.x + cloud.z, p.z * cloud.y + cloud.w);
    const float a = material_textures[NonUniformResourceIndex(tex - 1u)].SampleLevel(material_sampler, uv, 0.0).a;
    return 1.0 - saturate(saturate(a + cloud2.y) * cloud2.x);
}

// The sun's irradiance at a surface point (a shadow ray toward it, the clouds' shadow).
float3 sun_at(float3 hp, float3 nh) {
    if (sun.w == 0.0) return 0.0;
    const float3 to_sun = normalize(sun.xyz);
    const float c = dot(nh, to_sun);
    return (c > 0.0 && lit_toward(hp, to_sun)) ? sun_color.rgb * (c * cloud_vis(hp)) : 0.0;
}

// Frosted glass (RTQ_FROSTED): whether a hit is on a translucent pane (its instance table entry's bits 8-31).
bool hit_translucent(uint instance, uint geometry) {
    if (!RTQ_FROSTED || geometry >= 24u) return false;
    const uint x = instances[instance].x;
    return (x & 0xFFu) < 64u && (((x >> 8) >> geometry) & 1u) != 0u;
}

// The light a frosted pane sends toward a ray that hit it: what it diffuses through itself of the light on its far side
// (the sun beyond it, through a shadow ray; the sky's ambient for its far face), tinted by its pattern's hue, and what it
// reflects of its near side's (its texture as the albedo). The pattern's brightness is its drawn look, not how much light
// it passes (the patterned glass's is a dark teal): only its hue tints the light, half way. Not the game's colour of the
// pane nor the radiance cache's: those are its look, lit by the game's fake glow.
static const float kPaneTransmission = 0.6;
static const float kPaneTint = 0.5;
static const float kPaneReflection = 0.1;
float3 pane_radiance(float3 hp, Surface s, float t) {
    const float3 nf = -s.n;
    const float3 pf = hp + nf * (kPaneSelf + 0.05);
    const float3 pn = hp + s.n * (0.02 + 0.002 * t);
    const float3 far_sky = gi2.y * lerp(back_ambient.rgb, ambient.rgb, saturate(nf.y * 0.5 + 0.5));
    const float3 near_sky = gi2.y * lerp(back_ambient.rgb, ambient.rgb, saturate(s.n.y * 0.5 + 0.5));
    const float peak = max(max(s.albedo.r, s.albedo.g), max(s.albedo.b, 1e-3));
    const float3 tint = lerp(float3(1.0, 1.0, 1.0), saturate(s.albedo / peak), kPaneTint);
    return (kPaneTransmission * tint * (sun_at(pf, nf) + far_sky) + kPaneReflection * s.albedo * (sun_at(pn, s.n) + near_sky)) / PI;
}

// The sky's light at a surface as a mirror shows it: the game's ambient for its normal, times the share of four fixed
// rays about the normal (45 degrees off it) that get out. Fixed, not random: the reflection is not averaged over frames.
// (Unoccluded, every wall and floor of a room behind the camera showed flat blue in a window.)
float3 sky_seen(float3 hp, float3 n) {
    const float3 tn = normalize(abs(n.y) < 0.99 ? cross(n, float3(0, 1, 0)) : cross(n, float3(1, 0, 0)));
    const float3 bn = cross(n, tn);
    float open = 0.0;
    [unroll] for (uint i = 0; i < 4u; ++i) {
        const float a = 1.5707963 * (float(i) + 0.5);
        if (lit_toward(hp, normalize(n + tn * cos(a) + bn * sin(a)))) open += 0.25;
    }
    return open * gi2.y * lerp(back_ambient.rgb, ambient.rgb, saturate(n.y * 0.5 + 0.5));
}

// The light a mirror shows of a surface the game did not draw in the previous frame (mirror_radiance, the probe):
// `cached`/`cacheL` the radiance cache's radiance there. Not known (the terrain): the cache's colour where it has it.
// Known: where the cache has it, the larger of the sun on it (sharp shadows) and the cell's light (its colour over the
// material's mean albedo: the irradiance the game drew it with, the bounce and the sky as seen there); elsewhere the sun
// and the sky it sees (sky_seen).
// OpenRFG64: `cached` is the share of the cache's cells it has there (cache_radiance_smooth; 1 or 0 from cache_radiance),
// and below a half the two shadings blend by it, rather than switch at a cell's edge.
float3 mirror_shade(Surface s, float3 hp, float cached, float3 cacheL) {
    const float3 direct = sun_at(hp, s.n);
    // (not known: the cache's light, times the terrain's detail where it has its baked colour map: albedo over mean)
    const float3 fromCache = s.known ? surface_radiance(s, max(direct, PI * cacheL / max(s.mean, 0.02)))
                                     : cacheL * (s.albedo / max(s.mean, 0.02));
    if (cached >= 0.5) return fromCache;
    const float3 own = surface_radiance(s, direct + sky_seen(hp, s.n));
    return cached > 0.0 ? lerp(own, fromCache, cached * 2.0) : own;
}

// The radiance a mirror shows of the surface a ray from `origin` along `dir` hit at `t`: what the game drew there in the
// previous frame where it saw it; otherwise the surface itself (hit_surface: its texture where its material has one), lit
// as mirror_shade says, without a random ray: the reflection stays still. `cone`: the ray's footprint at its origin (m)
// and its spread (radians) for the texture's level of detail.
float3 mirror_radiance(float3 origin, float3 dir, float t, uint instance, uint geometry, uint primitive, float2 bary,
                       float3x4 to_world, float2 cone) {
    if (hit_translucent(instance, geometry))
        return pane_radiance(origin + dir * t, hit_surface(instance, geometry, primitive, bary, to_world, dir, cone.x + cone.y * t), t);
    // OpenRFG64: what the game drew there within 4 % (its LODs and skinning differ from the rays' meshes: at 2 % the
    // mirror switched between the two looks from pixel to pixel), faded into the mirror's own shading at the screen's edge
    float3 seen;
    float edge;
    const bool shown = seen_radiance_at(origin + dir * t, 0.04, 0.25, seen, edge);
    if (shown && edge >= 1.0) return seen;
    const Surface s = hit_surface(instance, geometry, primitive, bary, to_world, dir, cone.x + cone.y * t);
    float3 cacheL;
    const float cached = cache_radiance_smooth(origin + dir * t, s.n, cacheL);
    const float3 own = mirror_shade(s, origin + dir * t + s.n * (0.02 + 0.002 * t), cached, cacheL);
    return shown ? lerp(own, seen, edge) : own;
}

// The footprint of the GI's and the glossy reflections' rays for the texture's level of detail: a wide cone (their lobes
// are wide; a blurred texture keeps their few rays from flickering).
static const float kDiffuseSpread = 0.15;

// What a clear pane passes where a ray crosses it: lerp(1, colour, alpha) of its material's texel there (1 without one).
// OpenRFG64: `emit`, the light a glow halo (an emitter among the transparent materials, GI.Glow) gives the ray there:
// its texel's colour times its alpha times its glow, over pi (the game adds it over what is behind); it tints nothing.
float3 pane_pass(uint instance, uint geometry, uint primitive, float2 bary, float3x4 to_world, float3 dir, float width,
                 out float3 emit) {
    emit = 0.0;
    const uint4 g = instances[instance];
    const uint page = g.x & 0xFFu;
    if (page >= 64u) return 1.0;
    const uint2 head = pages[NonUniformResourceIndex(page)].Load2(g.w);
    const uint2 geo = pages[NonUniformResourceIndex(page)].Load2(g.w + 8 + geometry * 8);
    if (head.y >= kMaterialSlots || geo.y >= kMaterialEntries || head.x == 0xFFFFFFFFu) return 1.0;
    const uint4 mat = materials[head.y * kMaterialEntries + geo.y];
    const uint tex = mat.x & 0xFFFFu;
    if ((mat.x & 0x80000000u) == 0u || tex == 0u || tex > kMaterialTextures) return 1.0;
    const bool short_indices = (g.z & 0x80000000u) != 0;
    const uint ibase = g.z & 0x7FFFFFFFu;
    const uint k = geo.x + primitive * 3;
    const uint i0 = index_at(page, ibase, short_indices, k), i1 = index_at(page, ibase, short_indices, k + 1),
               i2 = index_at(page, ibase, short_indices, k + 2);
    const float3 v0 = asfloat(pages[NonUniformResourceIndex(page)].Load3(g.y + i0 * 12));
    const float3 v1 = asfloat(pages[NonUniformResourceIndex(page)].Load3(g.y + i1 * 12));
    const float3 v2 = asfloat(pages[NonUniformResourceIndex(page)].Load3(g.y + i2 * 12));
    const float3x3 m = (float3x3)to_world;
    float3 n = cross(mul(m, v1 - v0), mul(m, v2 - v0));
    const float area2 = length(n);
    if (!(area2 > 1e-10)) return 1.0;
    n /= area2;
    const float2 tiling = float2(f16tof32(mat.y & 0xFFFFu), f16tof32(mat.y >> 16));
    const float3 color = float3(f16tof32(mat.z & 0xFFFFu), f16tof32(mat.z >> 16), f16tof32(mat.w & 0xFFFFu));
    const uint uvBase = g.y + uv_offset(head.x), uvStride = uv_stride(head.x);
    const float2 t0 = asfloat(pages[NonUniformResourceIndex(page)].Load2(uvBase + i0 * uvStride)) * tiling;
    const float2 t1 = asfloat(pages[NonUniformResourceIndex(page)].Load2(uvBase + i1 * uvStride)) * tiling;
    const float2 t2 = asfloat(pages[NonUniformResourceIndex(page)].Load2(uvBase + i2 * uvStride)) * tiling;
    const float2 uv = t0 + bary.x * (t1 - t0) + bary.y * (t2 - t0);
    uint w, h, levels;
    material_textures[NonUniformResourceIndex(tex - 1u)].GetDimensions(0, w, h, levels);
    const float2 d1 = t1 - t0, d2 = t2 - t0;
    const float texels2 = abs(d1.x * d2.y - d1.y * d2.x) * float(w) * float(h);
    float lod = 0.5 * log2(max(texels2, 1e-12) / area2) + log2(max(width, 1e-5) / max(abs(dot(n, dir)), 0.05));
    lod = clamp(lod, 0.0, float(levels) - 1.0);
    const float4 texel = material_textures[NonUniformResourceIndex(tex - 1u)].SampleLevel(material_sampler, uv, lod);
    const float3 c = saturate(texel.rgb * color);
    const float a = saturate(texel.a);
    if ((mat.x & 0x40000000u) != 0u) {
        const float3 l = c * a * f16tof32(mat.w >> 16) / PI;
        emit = all(isfinite(l)) ? l : 0.0;
        return float3(1.0, 1.0, 1.0);
    }
    const float3 pass = lerp(float3(1.0, 1.0, 1.0), c, a);
    return all(pass == pass) ? pass : float3(1.0, 1.0, 1.0);
}

// (the sun's tint through the glass: what it passes alone; a glow halo passes all of it)
float3 pane_pass(uint instance, uint geometry, uint primitive, float2 bary, float3x4 to_world, float3 dir, float width) {
    float3 emit;
    return pane_pass(instance, geometry, primitive, bary, to_world, dir, width, emit);
}

// counts a pane at distance d along the ray unless one within kPaneThickness of it was (its other face)
bool new_pane(float d, inout float4 seen, inout uint count) {
    if (abs(d - seen.x) < kPaneThickness || abs(d - seen.y) < kPaneThickness || abs(d - seen.z) < kPaneThickness ||
        abs(d - seen.w) < kPaneThickness)
        return false;
    if (count == 0u) seen.x = d;
    else if (count == 1u) seen.y = d;
    else if (count == 2u) seen.z = d;
    else seen.w = d;
    ++count;
    return true;
}

// The clear panes a ray crosses (GI.WindowTint, the pass's flags & 64), so that the light it brings back through a window
// takes the window's colour, as the sun's does (sun_tint.hlsl): gathered in the ray's own traversal (RT_PROCEED_PANES:
// the clear glass candidates it passes, the glass-only instances' and the clear glass geometries of the others, all
// non-opaque in the rays' scene: tlas.cpp), each pane once (its faces within kPaneThickness), at most 4, with what it lets
// through where the ray crosses it (pane_pass); then panes_through: the product of those before the ray's hit. Until
// 0.1.17 glass_through traced two more queries along each ray for them: the GI a quarter dearer.
#define RTQ_TINT ((flags & 64u) != 0u)
struct Panes {
    float4 t;   // their distances along the ray
    float3 c0;  // what each lets through
    float3 c1;
    float3 c2;
    float3 c3;
    float3 e0;  // OpenRFG64: the light each gives the ray (a glow halo's: pane_pass)
    float3 e1;
    float3 e2;
    float3 e3;
    uint n;
};

Panes panes_none() {
    Panes p;
    p.t = float4(-1e30, -1e30, -1e30, -1e30);
    p.c0 = float3(1.0, 1.0, 1.0);
    p.c1 = p.c0;
    p.c2 = p.c0;
    p.c3 = p.c0;
    p.e0 = float3(0.0, 0.0, 0.0);
    p.e1 = p.e0;
    p.e2 = p.e0;
    p.e3 = p.e0;
    p.n = 0u;
    return p;
}

// a pane at d not counted yet (none within kPaneThickness of it: its other face), with room for it
bool panes_new(Panes p, float d) {
    return p.n < 4u && abs(d - p.t.x) >= kPaneThickness && abs(d - p.t.y) >= kPaneThickness &&
           abs(d - p.t.z) >= kPaneThickness && abs(d - p.t.w) >= kPaneThickness;
}

void panes_add(inout Panes p, float d, float3 c, float3 e) {
    if (p.n == 0u) {
        p.t.x = d;
        p.c0 = c;
        p.e0 = e;
    } else if (p.n == 1u) {
        p.t.y = d;
        p.c1 = c;
        p.e1 = e;
    } else if (p.n == 2u) {
        p.t.z = d;
        p.c2 = c;
        p.e2 = e;
    } else {
        p.t.w = d;
        p.c3 = c;
        p.e3 = e;
    }
    ++p.n;
}

// What the panes before `tmax` (the ray's hit, or its length) let through of the light along the ray: a candidate the
// traversal reported before it found a nearer hit is left out.
float3 panes_through(Panes p, float tmax) {
    float3 c = float3(1.0, 1.0, 1.0);
    if (p.n > 0u && p.t.x < tmax) c *= p.c0;
    if (p.n > 1u && p.t.y < tmax) c *= p.c1;
    if (p.n > 2u && p.t.z < tmax) c *= p.c2;
    if (p.n > 3u && p.t.w < tmax) c *= p.c3;
    return c;
}

// OpenRFG64: the light the glow halos before `tmax` give the ray (as panes_through, those beyond its hit left out).
// A halo is a sprite far larger than its light, and one on a character (a light on Mason's gear) covered his clothes:
// rays leaving them crossed it at once, and his clothes flashed its colour. A halo's light fades in over the first
// kGlowNear metres of the ray.
static const float kGlowNear = 1.0;
float3 panes_glow(Panes p, float tmax) {
    float3 l = float3(0.0, 0.0, 0.0);
    if (p.n > 0u && p.t.x < tmax) l += p.e0 * saturate(p.t.x / kGlowNear);
    if (p.n > 1u && p.t.y < tmax) l += p.e1 * saturate(p.t.y / kGlowNear);
    if (p.n > 2u && p.t.z < tmax) l += p.e2 * saturate(p.t.z / kGlowNear);
    if (p.n > 3u && p.t.w < tmax) l += p.e3 * saturate(p.t.w / kGlowNear);
    return l;
}

// RT_PROCEED (rt_query.hlsli) that also gathers the clear panes the ray passes into `panes` (a Panes from panes_none),
// with RTQ_TINT; `spread`: the ray's cone, for the texel's level of detail at a pane (spread x its distance).
#define RT_PROCEED_PANES(q, panes, spread)                                                                        \
    while (q.Proceed()) {                                                                                         \
        const uint rtq_c = q.CandidateInstanceContributionToHitGroupIndex();                                      \
        const uint rtq_g = q.CandidateGeometryIndex();                                                            \
        if (rtq_g >= 23u || !((rtq_c >> rtq_g) & 1u)) {                                                           \
            if (RTQ_SOLID(q)) q.CommitNonOpaqueTriangleHit();                                                     \
        } else if (RTQ_TRANSLUCENT(q, rtq_c, rtq_g)) {                                                            \
            RTQ_TRANSLUCENT_STEP(q)                                                                               \
        } else {                                                                                                  \
            const float rtq_d = q.CandidateTriangleRayT();                                                        \
            if (panes_new(panes, rtq_d)) {                                                                        \
                float3 rtq_e;                                                                                     \
                const float3 rtq_p = pane_pass(q.CandidateInstanceID(), rtq_g, q.CandidatePrimitiveIndex(),       \
                                               q.CandidateTriangleBarycentrics(), q.CandidateObjectToWorld3x4(),  \
                                               q.WorldRayDirection(), (spread) * rtq_d, rtq_e);                   \
                if (RTQ_TINT || any(rtq_e > 0.0)) panes_add(panes, rtq_d, RTQ_TINT ? rtq_p : (float3)1, rtq_e); \
            }                                                                                                     \
        }                                                                                                         \
    }

// The light leaving a surface a second-bounce ray hit: what the game drew there where it saw it (in the previous frame,
// else in the radiance cache); otherwise the surface itself (hit_surface) under the sun and the sky it sees (one ray,
// the end of the path).
float3 shade_hit2(float3 origin, float3 dir, float t, uint instance, uint geometry, uint primitive, float2 bary, float3x4 to_world,
                  uint seed) {
    if (hit_translucent(instance, geometry))
        return pane_radiance(origin + dir * t, hit_surface(instance, geometry, primitive, bary, to_world, dir, kDiffuseSpread * t), t);
    float3 seen;
    if (seen_radiance(origin + dir * t, seen))
        return seen;
    const float3 nh = hit_normal(instance, geometry, primitive, to_world, dir);
    if (cache_radiance(origin + dir * t, nh, seen))
        return seen;
    const Surface s = hit_surface(instance, geometry, primitive, bary, to_world, dir, kDiffuseSpread * t);
    const float3 hp = origin + dir * t + s.n * (0.02 + 0.002 * t);
    float3 e = sun_at(hp, s.n);
    if (gi2.y > 0.0) {
        const uint s1 = hash(seed), s2 = hash(s1 + 0x9E3779B9u);
        const float3 d = cosine_dir(s.n, unit(s1), unit(s2));
        if (lit_toward(hp, d)) e += gi2.y * PI * sky_radiance(d);  // cosine-weighted: E = pi L
    }
    return surface_radiance(s, e);
}

// The radiance leaving the surface a ray from `origin` along `dir` hit at `t`: what the game drew there in the previous
// frame where it saw it (its sun, lights, glow and GI: the bounces before, a frame each), or earlier as the world
// radiance cache keeps it (radiance_cache.hlsli: out of view now); otherwise the surface itself (hit_surface: its
// texture's colour where its material has one) under the sun (a shadow ray) and what one cosine-weighted ray from it
// brings back (`seed`): the sky's radiance where it gets out, the light of the surface it meets otherwise (shade_hit2: a
// second bounce). Never the whole sky regardless of what is around it: lit that way, every hidden or off-screen wall and
// ceiling lit interiors with a flat ambient light.
// GI.SunBounceAlbedo (gi2.z): the game's textures are authored dark under a very bright sun (its terrain sends on about
// 0.03 of the sun it gets, where real ground sends on 0.15 to 0.3), so what lights the shade beside sunlit ground, its
// bounce, came out far weaker than the game's own fill. The light a sunlit surface sends on is scaled as if its material
// (its mean albedo; the terrain's: GI.TerrainAlbedo) were no darker than gi2.z, at most 32 times (the terrain's mean is
// 0.014: at most 8 times stopped its floor at 0.11); 1 for a surface in shade (its light, the sky's and the bounces',
// stays as traced: the bounces' feedback through the game's colour stays where it was) and with gi2.z 0. Whether the sun reaches it: a ray toward the sun from just before the hit (its own
// surface stops it when it faces away).
float sun_bounce_scale(float mean) {
    return gi2.z > mean ? min(gi2.z / max(mean, 1e-3), 32.0) : 1.0;
}

// GI.ShadeBounceAlbedo (gi2.w): the same for a surface in shade, whose light (the sky's, the lights' and the bounces')
// then goes on as if its material were no darker than gi2.w: the second and later bounces (an overhang's ceiling onto its
// floor, the light through a room). They feed back through the next frames (the game's colour and the radiance cache
// hold them), each round passing on at most gi2.w of the last (at most 0.5: main.cpp).
float shade_bounce_scale(float mean) {
    return gi2.w > mean ? min(gi2.w / max(mean, 1e-3), 32.0) : 1.0;
}

// OpenRFG64: the most of its light a bounce may pass on (the hit's albedo there times the scale, times GI.Bounce): the
// bounces feed back through the next frames without end (one more a frame: the game's colour and the radiance cache hold
// the last ones), and the floors above, set by the texture's MEAN, gave a texel brighter than that mean (or a dark
// texture's glow) a round trip above 1: bright spots growing while watched, up to GI.Clamp. At most kBounceGainMost, the
// light is under 1% of itself after kMaxBounces of them (0.01^(1/12)): 12 bounces at most in effect.
// OpenRFG (VOM): per channel, by the albedo's brightest one, not its luminance: a saturated colour's brightest channel
// passes on its luminance's gain times their ratio (up to 4.7 for a pure red), so its red went round above 1 while its
// luminance stayed in bounds.
static const float kMaxBounces = 12.0;
static const float kBounceGainMost = 0.681;
float bounce_gain_most(float3 albedo) {
    const float top = max(albedo.r, max(albedo.g, albedo.b));
    return kBounceGainMost / max(top * max(gi2.x, 1e-3), 1e-4);
}

// OpenRFG (VOM): what the game draws is not always the albedo the core has for it: the terrain has one for the whole
// world (GI.TerrainAlbedo: the ground at Parker's safehouse draws about 1.4 times it, the GI census's lit colour over the
// sun), a material its diffuse map (the game's shaders add detail maps and blends). A round trip through the drawn colour
// passes on its true albedo times the scale: capped as if that albedo might be this many times the core's, each
// channel's round trip stays below 1 up to that far off over kBounceGainMost (the terrain's: 2.2 times; the ground and a
// canopy over it glowed ever redder at 0.97-1.02 without it). (2 for the terrain darkened an overhang's deepest shade by
// a third.)
static const float kAlbedoDoubtTerrain = 1.5;
static const float kAlbedoDoubtMaterial = 1.25;

// The light leaving a hit the game drew (`seen`: its drawn colour's radiance in the previous frame, or the radiance
// cache's; `hp`: the hit, just off its surface): all of it at the shade floor's scale (GI.ShadeBounceAlbedo), capped
// with the albedo's doubt (it is fed back: it holds the GI's own light of the frames before); and for a sunlit hit, the
// sun's own light there (sun_at: a shadow ray and the clouds, nothing fed back) taken up to the sun floor's
// (GI.SunBounceAlbedo) at the core's albedo's brightness, in the hue the game drew the hit in (the core's can be off in
// it: the terrain's single albedo is redder than some maps' ground; a sunlit hit's drawn colour is mostly the sun on its
// own albedo). An overhang's floor keeps the whole bounce of the sunlit ground beside it; the light that goes round and
// round passes on less than it got.
float3 bounced_light(float3 seen, float3 hp, Surface s) {
    const float3 lw = float3(0.2126, 0.7152, 0.0722);
    const float mean = dot(s.mean, lw);
    const float doubt = s.known ? kAlbedoDoubtMaterial : kAlbedoDoubtTerrain;
    const float shaded = min(shade_bounce_scale(mean), bounce_gain_most(s.albedo * doubt));
    float3 l = seen * shaded;
    const float sunlit = min(sun_bounce_scale(mean), bounce_gain_most(s.albedo));
    if (sunlit > shaded && sun.w != 0.0) {
        const float y = dot(seen, lw);
        const float3 hue = y > 1e-6 ? seen / y : s.albedo / max(dot(s.albedo, lw), 1e-6);
        l += hue * (dot(s.albedo, lw) * (sunlit - shaded) / PI * dot(sun_at(hp, s.n), lw));
    }
    return l;
}

// OpenRFG64: the reflections' lobe exponent of the material a ray hit (its Specular_Power x Reflections.GlossScale,
// scene.cpp pack_material), `fallback` (Reflections.Gloss) where it has none: no material, not known, the terrain.
float material_gloss(uint instance, uint geometry, float fallback) {
    const uint4 g = instances[instance];
    const uint page = g.x & 0xFFu;
    if (page >= 64u) return fallback;
    const uint2 head = pages[NonUniformResourceIndex(page)].Load2(g.w);
    const uint2 geo = pages[NonUniformResourceIndex(page)].Load2(g.w + 8 + geometry * 8);
    if (head.y >= kMaterialSlots || geo.y >= kMaterialEntries) return fallback;
    const uint x = materials[head.y * kMaterialEntries + geo.y].x;
    const uint code = (x >> 16) & 0xFFu;
    if ((x & 0x80000000u) == 0u || (x & 0x20000000u) != 0u || code == 0u) return fallback;
    return exp2(float(code) / 16.0);
}

float3 shade_hit(float3 origin, float3 dir, float t, uint instance, uint geometry, uint primitive, float2 bary, float3x4 to_world,
                 uint seed) {
    if (hit_translucent(instance, geometry))
        return pane_radiance(origin + dir * t, hit_surface(instance, geometry, primitive, bary, to_world, dir, kDiffuseSpread * t), t);
    // (OpenRFG64: its albedo first, for the bounce's cap)
    const Surface s = hit_surface(instance, geometry, primitive, bary, to_world, dir, kDiffuseSpread * t);
    float3 seen;
    const float3 hp = origin + dir * t + s.n * (0.02 + 0.002 * t);
    if (seen_radiance(origin + dir * t, seen))
        return bounced_light(seen, hp, s);
    const float3 nh = hit_normal(instance, geometry, primitive, to_world, dir);
    if (cache_radiance(origin + dir * t, nh, seen))  // seen before, out of view now
        return bounced_light(seen, hp, s);
    const float mean = dot(s.mean, float3(0.2126, 0.7152, 0.0722));
    const float most = bounce_gain_most(s.albedo);
    float3 e = sun_at(hp, s.n) * min(sun_bounce_scale(mean), most);  // the sun's light (0 in shade), then the rest of it in shade's
    float3 rest;
    const uint s1 = hash(seed), s2 = hash(s1 + 0x9E3779B9u);
    const float3 d = cosine_dir(s.n, unit(s1), unit(s2));
    RayDesc ray;
    ray.Origin = hp;
    ray.Direction = d;
    ray.TMin = 0.0;
    ray.TMax = gi.y;
    RayQuery<RAY_FLAG_NONE> q;
    q.TraceRayInline(scene, RAY_FLAG_NONE, 0x01, ray);
    RT_PROCEED(q);
    if (q.CommittedStatus() != COMMITTED_TRIANGLE_HIT)
        rest = gi2.y * PI * sky_radiance(d);  // cosine-weighted: E = pi L
    else
        rest = PI * shade_hit2(hp, d, q.CommittedRayT(), q.CommittedInstanceID(), q.CommittedGeometryIndex(),
                               q.CommittedPrimitiveIndex(), q.CommittedTriangleBarycentrics(), q.CommittedObjectToWorld3x4(),
                               hash(s2 ^ 0x27D4EB2Fu));
    return surface_radiance(s, e + rest * min(shade_bounce_scale(mean), most));
}
