// OpenRFG64: what the clear glass in front of each pixel does to what is seen through it (GI.GlassTint). The game blends
// its glass over the scene (SRC_ALPHA, INV_SRC_ALPHA): what is behind it only darkens, toward the glass's own lit colour,
// never takes its colour. Here a ray from the camera to the pixel's opaque surface (the sky: 2 km) gathers the clear panes
// it crosses, each once (its faces within kPaneThickness), with what each lets through where the ray crosses it
// (pane_pass: lerp(1, its texel's colour, its alpha), as the GI's rays and the sun's tint take it), and the plugin
// multiplies the lit scene by the result before the glass is drawn (render/gi.cpp on_lit; after the copy the rays read,
// so the tint never feeds back into the GI or the reflections).
//   view_tint (u7, the plugin's RGBA8): rgb lerp(1, the panes' product over its brightest channel, GI.GlassTint); a 1.
// Only the colour: the game's blend already takes the light the glass stops, so its brightness here would darken twice.
// Clear glass for the rays as sun_tint.hlsl has it: the clear glass geometries of the non-opaque instances, every
// geometry of the glass-only ones (tlas.cpp; RAY_FLAG_CULL_OPAQUE: only those come up), the translucent (frosted) glass
// left out: the game draws it opaque, it is the surface itself. A glow halo passes all (pane_pass).
// Its own pass (no inlined work in glass_light.hlsl: a heavier pipeline there took the driver ~19 s to build).
#include "trace_common.hlsli"
RWTexture2D<unorm float4> view_tint : register(u7);

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= size)) return;
    const int2 px = int2(id.xy);
    const float3 dir = normalize(view_ray(px));
    float3 p;
    float tmax = 2000.0;
    if (position_at(px, p)) tmax = max(length(p - cam_origin.xyz) - 0.02, 0.0);
    float3 tint = float3(1.0, 1.0, 1.0);
    if (tmax > 0.05) {
        const float pixelAngle = 2.0 / (proj.y * float(size.y));  // the pixel's footprint: the pattern as fine as it shows
        RayDesc ray;
        ray.Origin = cam_origin.xyz;
        ray.Direction = dir;
        ray.TMin = 0.05;
        ray.TMax = tmax;
        float4 seen = float4(-1e30, -1e30, -1e30, -1e30);
        uint count = 0u;
        RayQuery<RAY_FLAG_CULL_OPAQUE> b;
        b.TraceRayInline(scene, RAY_FLAG_CULL_OPAQUE, 0x01, ray);
        while (b.Proceed()) {
            const uint c = b.CandidateInstanceContributionToHitGroupIndex();
            const uint g = b.CandidateGeometryIndex();
            const float d = b.CandidateTriangleRayT();
            if (g < 23u && ((c >> g) & 1u) != 0u && !RTQ_TRANSLUCENT(b, c, g) && count < 4u && new_pane(d, seen, count))
                tint *= pane_pass(b.CandidateInstanceID(), g, b.CandidatePrimitiveIndex(), b.CandidateTriangleBarycentrics(),
                                  b.CandidateObjectToWorld3x4(), dir, pixelAngle * d);
        }
    }
    const float most = max(tint.r, max(tint.g, tint.b));
    const float3 hue = most > 1e-3 ? tint / most : float3(1.0, 1.0, 1.0);
    const float3 m = lerp(float3(1.0, 1.0, 1.0), hue, saturate(glass.w));
    view_tint[px] = float4(all(m == m) ? saturate(m) : float3(1.0, 1.0, 1.0), 1.0);
}
