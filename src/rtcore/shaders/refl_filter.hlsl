// Reflections, pass 3 of 3 (OpenRFG64): the accumulated reflections averaged over a neighbourhood into the texture the
// patched lit shaders read as their specular ambient (t16). Was GI's filter (gi_filter.hlsl), a fixed radius; now the
// radius grows with how far the reflected surface is from the reflecting one (the hit distance, refl_traced's alpha):
// a near reflection stays sharp, a far one blurs, as a rough mirror's does. The rays meet only what is in the TLAS (the
// mirrored world around the camera: far roads and terrain are coarse or missing), and the blur hides that where it
// shows most, far along the ray.
//  - the blur's full radius (Reflections.BlurDistance metres and beyond; misses, out to the sky, count as far) is
//    glass.w pixels (about 12 at 1080 lines), less for a surface far from the camera (it covers fewer pixels)
//  - its samples (7 x 7 at most, spread over the radius) are weighed by how far they are and by how well their depth
//    matches the plane of the centre's surface (its depth's slope), so a road blurs along its length, not into the car
//    in front of it.
// The bindings are GI's filter's (the same table layout) with t2 the traced reflections (their hit distance).

Texture2D<float4> history : register(t0);
Texture2D<float> depth : register(t1);
Texture2D<float4> traced : register(t2);
RWTexture2D<float4> reflection : register(u0);

cbuffer Frame : register(b0) {
    float4 cam_right;
    float4 cam_up;
    float4 cam_forward;
    float4 cam_origin;
    float4 proj;
    float4 range;
    float4 sun;
    uint2 size;
    float tolerance;
    uint flags;           // 2: reversed depth
    uint4 shadow;         // y: the least radius (Reflections.FilterRadius)
    float4 reproject[4];
    float4 prev;
    float4 ambient;
    float4 back_ambient;
    float4 sun_color;
    float4 gi;
    float4 gi2;
    float4 world;
    float4 sky_probe;
    float4 fog;
    float4 fog_color;
    float4 fog2;
    float4 fog3;
    float4 glass;         // z: the hit distance (m) of the full blur (Reflections.BlurDistance; 0 none); w: its radius (px)
};

float view_depth(int2 p) {
    const float d = depth[uint2(p)] / range.x;
    const bool reversed = (flags & 2) != 0;
    if (reversed ? d <= 0.0 : d >= 1.0) return -1.0;
    return proj.w / (d - proj.z);
}

// The slope of the view depth along one axis at p: the gentler of the two sides (an edge on one side is not the plane's)
float depth_slope(int2 p, int2 axis, float z0) {
    const float za = view_depth(clamp(p + axis, int2(0, 0), int2(size) - 1));
    const float zb = view_depth(clamp(p - axis, int2(0, 0), int2(size) - 1));
    const float sa = za < 0.0 ? 1e9 : za - z0, sb = zb < 0.0 ? 1e9 : z0 - zb;
    const float s = abs(sa) < abs(sb) ? sa : sb;
    return abs(s) < z0 * 0.25 ? s : 0.0;
}

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= size)) return;
    const int2 px = int2(id.xy);
    const float z0 = view_depth(px);
    if (z0 < 0.0) {
        reflection[id.xy] = float4(0.0, 0.0, 0.0, 0.0);
        return;
    }
    // how far what this pixel reflects is: the mean of the hit distances around it (one ray a pixel: noisy alone)
    float hd = 0.0, hn = 0.0;
    [unroll] for (int dy = -1; dy <= 1; ++dy) {
        [unroll] for (int dx = -1; dx <= 1; ++dx) {
            const float a = traced[uint2(clamp(px + int2(dx, dy), int2(0, 0), int2(size) - 1))].a;
            if (a > 0.0) {
                hd += a;
                hn += 1.0;
            }
        }
    }
    hd = hn > 0.0 ? hd / hn : 0.0;
    const float blur = glass.z > 0.0 ? saturate(hd / glass.z) : 0.0;
    const float r = max(float(shadow.y), glass.w * blur * clamp(6.0 / z0, 0.25, 1.0));
    if (r < 0.5) {
        reflection[id.xy] = float4(history[id.xy].rgb, 1.0);
        return;
    }
    const int taps = int(min(ceil(r), 3.0));
    const float step = max(r / 3.0, 1.0);
    const float sx = depth_slope(px, int2(1, 0), z0), sy = depth_slope(px, int2(0, 1), z0);
    const float tol = max(z0 * 0.02, 0.02);
    const float spread = r * r * 0.5 + 1.0;
    float3 sum = 0.0;
    float wsum = 0.0;
    for (int y = -taps; y <= taps; ++y) {
        for (int x = -taps; x <= taps; ++x) {
            const float2 o = float2(x, y) * step;
            const int2 q = clamp(px + int2(round(o)), int2(0, 0), int2(size) - 1);
            const float z = view_depth(q);
            if (z < 0.0) continue;
            const float2 d = float2(q - px);
            const float plane = z0 + sx * d.x + sy * d.y;
            const float w = exp(-abs(z - plane) / tol) * exp(-dot(d, d) / spread);
            sum += history[uint2(q)].rgb * w;
            wsum += w;
        }
    }
    reflection[id.xy] = float4(wsum > 0.0 ? sum / wsum : history[id.xy].rgb, 1.0);
}
