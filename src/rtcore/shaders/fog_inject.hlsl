// The volumetric fog, pass 1 of 3: how much of the sun and of the sky reaches each froxel of a camera-aligned grid
// (fog3.x by fog3.y cells across the screen, fog2.w slices in depth from fog2.y to fog2.z metres, exponential). From
// points of the froxel each frame (fog4.x of them, Fog.Rays; kYoungRays while the froxel has fewer samples than that:
// the screen's edges as the camera turns, the first frame after a cut): a shadow ray toward a point of the sun's disk
// (sky_probe.w: the tangent of its angular radius, as the shadows'), and a ray up into a cosine-weighted direction
// (kSkyRay long: under a roof, indoors, it meets something). The points follow low-discrepancy sequences over the frames
// (R3 for the point in the froxel, R2 for the point of the sun's disk and for the sky's direction; each froxel its own
// offsets into them), so that the frames averaged cover the froxel evenly where independent random points would bunch
// up and leave gaps: the noise the average keeps. Averaged with what the froxel's centre had in the previous frame
// (reprojected, read between froxels; fog3.z: that frame's grid is there) over fog3.w frames' samples at most.
// With fog4.w (Fog.Walls) a point behind the scene's surface at its own pixel (the depth buffer's: behind a wall, the
// ground, the player) does not count: a froxel's light is that of its air the camera sees, so that one across a wall
// (a wall seen at a slant crosses many, each a few pixels wide and metres deep) does not carry the fog beyond the wall,
// lit outside, into a dark room in front of it. A frame whose points are all behind leaves the froxel as it is, but for
// one hardly seen in front of the surfaces (w, the share of its points in front, under kSeen): there they count, the
// more the less it is seen, so that the froxels behind the surfaces keep the light where they are (read between
// froxels past a silhouette, or seen through a crack).
//   u0 (RGBA16F): the sun's visibility, the sky's, the samples averaged, w the share of the points in front of the
//   surfaces (1 without Fog.Walls)
// OpenRFG64: and, in fog_vis's second grid (slice + n: fog_common.hlsli vis_depth_tc), the share of the sky rays that
// met something within kRoof (x), averaged as the rest: a ceiling near the air, indoors (the indoor dust's gate,
// fog_integrate.hlsl); a rock arch or an overhang high above is not one. The sky ray is traced in two pieces for it (up
// to kRoof, then on only if that missed): the sky's visibility as before. OpenRFG (VOM): yzw the light of the surfaces
// around (Fog.Bounce), averaged as the rest; the third grid (rgb) the emitters' and the traced lights' light, averaged
// over fewer frames when emitter_fog.w says so (Fog.LightsHistory: a muzzle flash lit the fog a twentieth of its light,
// a car's beams dragged a trail of lit fog behind them).
#include "fog_common.hlsli"
#include "emitters.hlsli"  // OpenRFG (VOM): the emitters' light in the fog (b2, as the GI's)
Texture3D<float4> fog_prev : register(t3);
RWTexture3D<float4> fog_out : register(u0);

static const float kSkyRay = 250.0;
static const float kRoof = 12.0;  // OpenRFG64: metres within which what hides the sky is a ceiling (the dust's gate)
static const uint kYoungRays = 4;  // the rays a froxel without that many samples yet takes (at most kRaysAtMost)
static const uint kRaysAtMost = 4;  // the rays a frame at most: each frame's share of the sequences
static const float kSeen = 0.1;     // (Fog.Walls) under this share of its points in front of the surfaces, a froxel takes
                                    // those behind them too
static const float kBounceRay = 80.0;  // OpenRFG (VOM): metres a bounce ray looks for a surface (bounce_air)
static const float kBounceMost = 2.0;  // and the most radiance it brings back (the game's colour 6.3: a lit screen's passes)
static const float kBounceGain = 4.0;     // a lit surface's at most this many times what the froxel has (its history)
static const float kBounceFloor = 0.02;   // or this radiance (the game's colour 0.06) where it has less

// Kronecker sequences in 32-bit fixed point, exact at any frame (Roberts' R_d: the increments 1 / phi_d^i, phi_d the
// root of x^(d+1) = x + 1): R3 for points in 3D, R2 in 2D. Frame f's ray r takes the index f kRaysAtMost + r (the
// sequences keep their spread at that stride).
static const uint3 kR3 = uint3(0xD1B54A33u, 0xABC98389u, 0x8CB92BA7u);
static const uint2 kR2 = uint2(0xC13FA9A9u, 0x91E10DA6u);
float fixed_unit(uint v) { return float(v >> 8) * (1.0 / 16777216.0); }

bool open_toward(float3 o, float3 d, float tmin, float tmax) {
    RayDesc ray;
    ray.Origin = o;
    ray.Direction = d;
    ray.TMin = tmin;
    ray.TMax = tmax;
    RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> q;
    q.TraceRayInline(scene, RAY_FLAG_NONE, 0x01, ray);
    RT_PROCEED(q);
    return q.CommittedStatus() != COMMITTED_TRIANGLE_HIT;
}

// OpenRFG (VOM) Fog.Bounce (emitter_fog.x, 0 none): the light the surfaces around send into the air at p, scattered
// toward the camera (`to_cam`, unit; g the fog's anisotropy). One ray into a direction of the whole sphere (u: two
// numbers in [0, 1)), and what it meets: the game's colour there in the previous frame (the light on it, its glow, a
// monitor's picture, a sunlit wall), else the radiance cache's (out of view); with the screens' picture quads it
// crosses (GI.ScreenLight). In the emitters' units (emitter_light_air: E times the scattering's peak over an even
// scattering's): 4 pi L for the sphere's one sample. A miss brings nothing (the sky's light is the sky's grid's).
// What lies within an emitter's sphere (a glowing mesh's own surface) brings nothing either: emitter_light_air samples
// that light toward it, and at most kBounceMost comes back. A lit surface's light, met by a few rays now and then,
// speckled the thick fog (the walls round the Fortress's cyan glow, each meeting worth twenty frames of its froxel's
// light): it comes back at most kBounceGain times what the froxel already has (`hist`, the luminance of its coloured
// light in the previous frame, in the emitters' units), or kBounceFloor where that is less, as temporal anti-aliasing
// clamps a pixel to its history. What many directions bring (the sunlit ground, a room's lit walls) builds up over the
// frames; a small bright patch met now and then does not. The screens' pictures are not held to it (a monitor's glow).
// The four froxels of a 2 x 2 tile take consecutive directions of the sequence each frame (fog_integrate.hlsl's 3 x 3
// filter averages them).
bool in_emitter(float3 x) {
    const uint count = min(emitter_head.x, 64u);
    for (uint i = 0; i < count; ++i) {
        const float4 pr = emitter_data[i * 2u];
        const float3 v = x - pr.xyz;
        if (dot(v, v) < 4.0 * pr.w * pr.w) return true;  // (within twice its radius: its mesh's corners)
    }
    return false;
}

float3 bounce_air(float3 p, float3 to_cam, float g, float2 u, float hist) {
    if (!(emitter_fog.x > 0.0)) return 0.0;
    const float z = 1.0 - 2.0 * u.x;
    const float r = sqrt(saturate(1.0 - z * z));
    const float a = 6.2831853 * u.y;
    const float3 d = float3(r * cos(a), z, r * sin(a));
    RayDesc ray;
    ray.Origin = p;
    ray.Direction = d;
    ray.TMin = 0.0;
    ray.TMax = kBounceRay;
    RayQuery<RAY_FLAG_NONE> q;
    q.TraceRayInline(scene, RAY_FLAG_NONE, 0x01, ray);
    RT_PROCEED(q);
    const bool hit = q.CommittedStatus() == COMMITTED_TRIANGLE_HIT;
    const float t = hit ? q.CommittedRayT() : kBounceRay;
    float3 l = 0.0;
    if (hit && !in_emitter(p + d * t)) {
        const float3 hp = p + d * t;
        float3 seen;
        if (seen_radiance(hp, seen)) {
            l += seen;
        } else {
            const float3 nh = hit_normal(q.CommittedInstanceID(), q.CommittedGeometryIndex(), q.CommittedPrimitiveIndex(),
                                         q.CommittedObjectToWorld3x4(), d);
            if (cache_radiance(hp, nh, seen)) l += seen;
        }
        // (the history in the emitters' units over 4 pi: a radiance)
        const float most = min(kBounceMost, max(kBounceGain * hist / (4.0 * PI), kBounceFloor));
        const float ys = dot(l, kLum);
        if (ys > most) l *= most / ys;
    }
    l += screens_along(p, d, t);
    const float c = dot(-d, to_cam);  // the light goes along -d: toward the camera when they line up
    const float ph = (1.0 - g * g) / pow(max(1.0 + g * g - 2.0 * g * c, 1e-4), 1.5);
    const float y = dot(l, kLum);
    if (y > kBounceMost) l *= kBounceMost / y;
    const float3 e = (4.0 * PI * emitter_fog.x * ph) * l;
    return all(isfinite(e)) ? e : 0.0;
}

// The view depth of the scene's surface at the screen position uv (0 to 1, y down); a great depth where there is none
// (the sky, the landmark layer).
float surface_depth(float2 uv) {
    float3 s;
    return position_at(int2(uv * float2(size)), s) ? dot(s - cam_origin.xyz, cam_forward.xyz) : 1e30;
}

[numthreads(4, 4, 4)]
void main(uint3 id : SV_DispatchThreadID) {
    const uint3 n = froxel_count();
    if (any(id >= n)) return;
    float4 hist = 0.0;
    float histRoof = 0.0;  // OpenRFG64: its near-roof share (fog_vis's second grid, x)
    float3 histBounce = 0.0;  // OpenRFG (VOM): the surfaces' light it scatters (the second grid, yzw: Fog.Bounce)
    float3 histLocal = 0.0;  // OpenRFG (VOM): the emitters' and the lights' light it scatters (the third grid)
    if (fog3.z != 0.0) {  // the froxel's centre in the previous frame's grid
        const float3 pc = cam_origin.xyz + view_ray_uv((float2(id.xy) + 0.5) / float2(n.xy)) * slice_depth(float(id.z) + 0.5);
        const float4 c = pc.x * reproject[0] + pc.y * reproject[1] + pc.z * reproject[2] + reproject[3];
        if (c.w > 1e-3) {
            const float2 ndc = c.xy / c.w;
            const float3 tc = float3(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5, depth_slice(c.w) / float(n.z));
            if (all(tc >= 0.0) && all(tc <= 1.0)) {
                const float s = tc.z * float(n.z);
                hist = fog_prev.SampleLevel(linear_clamp, float3(tc.xy, vis_depth_tc(s, n.z, 0)), 0);
                const float4 g1 = fog_prev.SampleLevel(linear_clamp, float3(tc.xy, vis_depth_tc(s, n.z, 1)), 0);
                histRoof = g1.x;
                histBounce = g1.yzw;
                histLocal = fog_prev.SampleLevel(linear_clamp, float3(tc.xy, vis_depth_tc(s, n.z, 2)), 0).rgb;
            }
        }
    }
    const uint rays = clamp(uint(fog4.x), 1u, kRaysAtMost);
    const uint k = hist.z < float(kYoungRays) ? max(rays, kYoungRays) : rays;
    // the froxel's own offsets into the sequences (the same every frame)
    const uint h0 = hash((id.x * 73856093u) ^ (id.y * 19349663u) ^ (id.z * 83492791u));
    const uint h1 = hash(h0 + 0x9E3779B9u), h2 = hash(h1 + 0x9E3779B9u), h3 = hash(h2 + 0x9E3779B9u);
    const uint h4 = hash(h3 + 0x9E3779B9u), h5 = hash(h4 + 0x9E3779B9u), h6 = hash(h5 + 0x9E3779B9u);
    // OpenRFG (VOM): the bounce rays' directions: the tile's offsets into the R2 sequence, each froxel of its 2 x 2 its own
    // place in each frame's 4
    const uint ht = hash(((id.x >> 1) * 73856093u) ^ ((id.y >> 1) * 19349663u) ^ (id.z * 83492791u) ^ 0x51ED270Bu);
    const uint h7 = hash(ht + 0x9E3779B9u), h8 = hash(h7 + 0x9E3779B9u);
    const uint place = (id.x & 1u) + 2u * (id.y & 1u);
    float3 l = 0.0, ta = 0.0, tb = 0.0;
    if (sun.w != 0.0) {
        l = normalize(sun.xyz);
        ta = normalize(abs(l.y) < 0.99 ? cross(l, float3(0, 1, 0)) : cross(l, float3(1, 0, 0)));
        tb = cross(l, ta);
    }
    // Fog.Walls: how much the points behind the surfaces count when a frame has only those (1 without it)
    const bool walls = fog4.w != 0.0;
    const float behind = walls ? saturate(1.0 - hist.w / kSeen) : 1.0;
    float2 all = 0.0, front = 0.0;  // the sun's and the sky's visibility summed: over all the points, over those in front
    float roofAll = 0.0, roofFront = 0.0;  // OpenRFG64: the sky rays that met something within kRoof, the same way
    float3 localAll = 0.0, localFront = 0.0;  // OpenRFG (VOM): the emitters' and the lights' light scattered toward the camera
    float3 bounceAll = 0.0, bounceFront = 0.0;  // and the surfaces' (Fog.Bounce)
    uint nfront = 0;
    for (uint r = 0; r < k; ++r) {
        const uint i = shadow.w * kRaysAtMost + r;
        const float2 uv = (float2(id.xy) + float2(fixed_unit(h0 + i * kR3.x), fixed_unit(h1 + i * kR3.y))) / float2(n.xy);
        const float z = slice_depth(float(id.z) + fixed_unit(h2 + i * kR3.z));
        const bool seen = !walls || z <= surface_depth(uv);
        if (!seen && behind == 0.0) continue;  // (it would not count: no rays)
        const float3 p = cam_origin.xyz + view_ray_uv(uv) * z;
        float2 v = 0.0;
        if (sun.w != 0.0) {
            const float rr = sqrt(fixed_unit(h3 + i * kR2.x)) * sky_probe.w, ph = 6.2831853 * fixed_unit(h4 + i * kR2.y);
            // (smooth through glass; the clouds' shadow, GI.CloudShadows)
            v.x = light_through(p, normalize(l + ta * (rr * cos(ph)) + tb * (rr * sin(ph)))) * cloud_vis(p);
        }
        const float3 up = cosine_dir(float3(0, 1, 0), fixed_unit(h5 + i * kR2.x), fixed_unit(h6 + i * kR2.y));
        const float roof = open_toward(p, up, 0.0, kRoof) ? 0.0 : 1.0;
        v.y = roof == 0.0 && open_toward(p, up, kRoof, kSkyRay) ? 1.0 : 0.0;
        // OpenRFG (VOM): the emitters' light at the point (one picked, a shadow ray), toward the camera; and the light of
        // the surfaces around it (Fog.Bounce: one ray, its direction from the R2 sequence too)
        const float3 toCam = normalize(cam_origin.xyz - p);
        const uint ib = (shadow.w * kRaysAtMost + r) * 4u + place;  // (the tile's 4 a ray, frame after frame)
        const float3 local = emitter_light_air(p, toCam, fog2.x, hash(h0 ^ (i * 0x27D4EB2Fu) ^ 0x165667B1u));
        const float3 bounce = bounce_air(p, toCam, fog2.x, float2(fixed_unit(h7 + ib * kR2.x), fixed_unit(h8 + ib * kR2.y)),
                                         dot(histLocal + histBounce, kLum));
        all += v;
        roofAll += roof;
        localAll += local;
        bounceAll += bounce;
        if (seen) {
            front += v;
            roofFront += roof;
            localFront += local;
            bounceFront += bounce;
            ++nfront;
        }
    }
    // the running average of the samples, over fog3.w frames' at most: each frame's weighs the same whatever its rays;
    // the points in front of the surfaces when the frame has any, else all of them as much as `behind` says
    const float samples = min(hist.z + float(k), max(fog3.w, 1.0) * float(rays));
    const float a = min(float(k) / samples, 1.0);
    const float2 v = nfront ? front / float(nfront) : all / float(k);
    const float b = nfront ? a : a * behind;
    fog_out[id] = float4(lerp(hist.xy, v, b), samples, walls ? lerp(hist.w, float(nfront) / float(k), a) : 1.0);
    // OpenRFG (VOM): with the surfaces' light (Fog.Bounce), averaged as the rest
    const float3 bv = nfront ? bounceFront / float(nfront) : bounceAll / float(k);
    fog_out[uint3(id.xy, id.z + n.z)] = float4(lerp(histRoof, nfront ? roofFront / float(nfront) : roofAll / float(k), b),
                                               max(lerp(histBounce, bv, b), 0.0));
    // OpenRFG (VOM): the emitters' and the lights' light, averaged as the rest (Fog.History) or over fewer frames
    // (emitter_fog.w: a frame's share at least, Fog.LightsHistory), so that a flash lights the fog while it lasts and the
    // light follows a moving lamp
    const float3 lv = nfront ? localFront / float(nfront) : localAll / float(k);
    const float bl = nfront ? max(a, emitter_fog.w) : max(a, emitter_fog.w) * behind;
    fog_out[uint3(id.xy, id.z + 2u * n.z)] = float4(max(lerp(histLocal, lv, bl), 0.0), 0.0);
}
