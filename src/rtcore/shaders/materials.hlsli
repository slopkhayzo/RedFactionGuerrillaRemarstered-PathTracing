#pragma once
// OpenRFG64: the meshes' geometry and materials as the rays read them, shared by trace_common.hlsli (GI, reflections,
// glass, fog) and sun_shadow.hlsl (alpha-tested shadows). The includer declares `instances` (the TLAS's instance table)
// in its own register first.

ByteAddressBuffer pages[64] : register(t0, space1);  // the geometry pool
// The meshes' materials (scene.h): a slot of 32 entries a mesh (its index in its geometry table's header), an entry per
// material map entry: x bits 0-15 its diffuse map's texture + 1 (0: none), bits 16-23 its reflections' lobe exponent
// (OpenRFG64: exp2(code / 16), 0 unset; material_gloss), bit 28 alpha-tested (OpenRFG64: kMaterialAlphaTest,
// rtq_solid_at), bit 29 the terrain's colour map, bit 30 an emitter, bit 31 set when the entry is known; y its tiling
// (half2); z its colour's r and g (half2); w its colour's b and its self-illumination (half2).
static const uint kMaterialSlots = 16384;
static const uint kMaterialEntries = 32;
static const uint kMaterialTextures = 4096;
StructuredBuffer<uint4> materials : register(t7);
Texture2D<float4> material_textures[4096] : register(t0, space2);
SamplerState material_sampler : register(s1);  // linear, wrapping

// OpenRFG (VOM): a submesh header's texture coordinates (its x, all bits set: none): their offset from the positions
// (256-aligned), and their stride, 12 bytes a vertex where the vertex normals sit beside them (kMeshNormals,
// scene.cpp: bit 0 a mesh's own, bit 1 a skinned mesh's bind pose, posed for each instance), else 8
uint uv_offset(uint hx) { return hx & ~0xFFu; }
uint uv_stride(uint hx) { return (hx & 3u) != 0u ? 12u : 8u; }

uint index_at(uint page, uint base, bool short_indices, uint k) {
    if (!short_indices) return pages[NonUniformResourceIndex(page)].Load(base + k * 4);
    const uint a = base + k * 2;
    const uint w = pages[NonUniformResourceIndex(page)].Load(a & ~3u);
    return (a & 2u) ? (w >> 16) : (w & 0xFFFFu);
}

// OpenRFG64: whether a candidate triangle stops a ray at its barycentrics `bary`: false only where its material is
// alpha-tested (the game's mat_flags 0x02: fences, grates, foliage) and its diffuse map's alpha there is under the game's
// reference (rl_renderer.cpp Rl_alpha_test_ref, 128 of 255). Anything else, or what cannot be read (no material yet,
// no texture, no texture coordinates), is solid, as before. Only instances with an alpha-tested material are non-opaque
// (tlas.cpp), so most candidates never come here; those that do cost one material read unless alpha-tested.
// Mip 0 (at most 256 texels): lower mips average the alpha toward the reference, and the holes would flicker.
bool rtq_solid_at(uint instance, uint geometry, uint primitive, float2 bary) {
    const uint4 g = instances[instance];
    const uint page = g.x & 0xFFu;
    if (page >= 64u) return true;
    const uint2 head = pages[NonUniformResourceIndex(page)].Load2(g.w);
    const uint2 geo = pages[NonUniformResourceIndex(page)].Load2(g.w + 8 + geometry * 8);
    if (head.y >= kMaterialSlots || geo.y >= kMaterialEntries) return true;
    const uint4 mat = materials[head.y * kMaterialEntries + geo.y];
    if ((mat.x & 0x90000000u) != 0x90000000u) return true;  // not known, or not alpha-tested
    const uint tex = mat.x & 0xFFFFu;
    if (tex == 0u || tex > kMaterialTextures || head.x == 0xFFFFFFFFu) return true;
    const bool short_indices = (g.z & 0x80000000u) != 0;
    const uint ibase = g.z & 0x7FFFFFFFu;
    const uint k = geo.x + primitive * 3;
    const uint i0 = index_at(page, ibase, short_indices, k), i1 = index_at(page, ibase, short_indices, k + 1),
               i2 = index_at(page, ibase, short_indices, k + 2);
    const float2 tiling = float2(f16tof32(mat.y & 0xFFFFu), f16tof32(mat.y >> 16));
    const uint uvBase = g.y + uv_offset(head.x), uvStride = uv_stride(head.x);
    const float2 t0 = asfloat(pages[NonUniformResourceIndex(page)].Load2(uvBase + i0 * uvStride));
    const float2 t1 = asfloat(pages[NonUniformResourceIndex(page)].Load2(uvBase + i1 * uvStride));
    const float2 t2 = asfloat(pages[NonUniformResourceIndex(page)].Load2(uvBase + i2 * uvStride));
    const float2 uv = (t0 + bary.x * (t1 - t0) + bary.y * (t2 - t0)) * tiling;
    const float a = material_textures[NonUniformResourceIndex(tex - 1u)].SampleLevel(material_sampler, uv, 0.0).a;
    return !(a < 0.5);  // (not a number: solid)
}
