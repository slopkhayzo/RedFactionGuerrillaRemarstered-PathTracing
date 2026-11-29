// The world radiance cache (radiance_cache.hlsli), pass 2 of 2: each cell seen this frame takes the mean of its samples
// into its value (a running average over about 16 frames while it stays in view; when it comes back after a second, a
// quarter of the way a frame, as the light there may have changed but one frame's few samples are noisy and taking them
// at once flickered); a cell not seen for half a minute is freed.

#include "trace_common.hlsli"

[numthreads(64, 1, 1)]
void main(uint3 id : SV_DispatchThreadID) {
    const uint s = id.x;
    if (s >= kCacheSlots || cache_keys[s] == 0u) return;
    const uint n = cache_accum[s * 4u + 3u];
    const uint now = shadow.w + 1u;
    float4 v = cache_value[s];
    const uint last = asuint(v.a);
    if (n) {
        const float3 mean = float3(cache_accum[s * 4u], cache_accum[s * 4u + 1u], cache_accum[s * 4u + 2u]) / (256.0 * float(n));
        const bool had = last != 0u && all(isfinite(v.rgb));
        // OpenRFG64: a cell whose light fell to under half (a lamp or a welder's light gone out) takes it half the way a
        // frame: kept at a sixteenth, its light stayed on the walls for seconds after the light was gone. The sky's and
        // the sun's light change far slower than that, and keep the running average.
        const float3 lw = float3(0.2126, 0.7152, 0.0722);
        // OpenRFG64: and a cell from before the game's lighting last moved (a new sector's sun, ambient and fog;
        // radiance_cache.hlsli cache_fresh) half the way a frame too, the old sector's colour gone in a few frames.
        const float rate = !cache_fresh(v) ? 0.5 : now - last < 60u ? (dot(mean, lw) < 0.5 * dot(v.rgb, lw) ? 0.5 : 0.0625) : 0.25;
        v.rgb = had ? lerp(v.rgb, mean, rate) : mean;
        v.a = asfloat(now);
        cache_value[s] = v;
        cache_accum[s * 4u + 0u] = 0u;
        cache_accum[s * 4u + 1u] = 0u;
        cache_accum[s * 4u + 2u] = 0u;
        cache_accum[s * 4u + 3u] = 0u;
    } else if (last != 0u && now - last > 1800u) {
        cache_keys[s] = 0u;
        cache_value[s] = float4(0.0, 0.0, 0.0, 0.0);
    }
}
