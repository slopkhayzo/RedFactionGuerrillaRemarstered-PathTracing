// The glass's light passes' packed alpha (glass_light.hlsl, glass_filter.hlsl): a glass sample's view depth, the sun's
// visibility there and the cosine of its angle, in the bits of one float. Bits 0-14: the depth in 1/16 m plus 1 (up to
// 2 km); 15-22: the visibility in 1/255; 23: always 1; 24-29: the cosine in 1/63; 30-31: 0. The float's exponent (bits
// 23-30) is then 1 to 127: a normal number whatever the values (never 0, a denormal, infinite or NaN), so that loads and
// stores keep it exactly. 0.0: no glass.

struct GlassSample {
    float t;       // the view depth (m)
    float vis;     // how much of the sun reaches the glass, 0 to 1
    float cosine;  // the cosine of the sun's angle to the glass
};

float glass_pack(float t, float vis, float cosine) {
    const uint tq = min(uint(round(max(t, 0.0) * 16.0)) + 1u, 32767u);
    const uint vq = uint(round(saturate(vis) * 255.0));
    const uint cq = uint(round(saturate(cosine) * 63.0));
    return asfloat(tq | (vq << 15) | (1u << 23) | (cq << 24));
}

bool glass_unpack(float a, out GlassSample g) {
    const uint u = asuint(a);
    g.t = float((u & 0x7FFFu)) / 16.0 - 1.0 / 16.0;
    g.vis = float((u >> 15) & 0xFFu) / 255.0;
    g.cosine = float((u >> 24) & 0x3Fu) / 63.0;
    return (u & (1u << 23)) != 0u && (u >> 30) == 0u;
}

// OpenRFG64: what the glass reflects before its blur (glass_light.hlsl -> glass_filter.hlsl), its alpha: the Fresnel term
// in 1/2047 (bits 0-10) and how far what it reflects is, in metres up to 2047 (bits 11-21; the sky 2000); bit 23
// always 1, the rest 0, so the float is normal whatever the values (as glass_pack). 0.0: no reflection.
float glass_refl_pack(float fresnel, float dist) {
    const uint fq = uint(round(saturate(fresnel) * 2047.0));
    const uint dq = min(uint(round(max(dist, 0.0))), 2047u);
    return asfloat(fq | (dq << 11) | (1u << 23));
}

bool glass_refl_unpack(float a, out float fresnel, out float dist) {
    const uint u = asuint(a);
    fresnel = float(u & 0x7FFu) / 2047.0;
    dist = float((u >> 11) & 0x7FFu);
    return (u & (1u << 23)) != 0u && (u >> 24) == 0u;
}
