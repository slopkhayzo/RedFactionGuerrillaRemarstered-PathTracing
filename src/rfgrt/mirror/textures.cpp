#include "mirror/textures.h"

#include <windows.h>
#include <d3d11.h>

#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "core/log.h"
#include "core/session.h"
#include "game/rfg.h"
#include "mirror/screen_quads.h"
#include "rt/link.h"

namespace textures {
namespace {

using rfgrt_scene::kMaxTextures;

std::atomic<bool> g_enabled{false};
std::mutex g_mutex;
std::unordered_map<uint32_t, uint32_t> g_ids;  // game texture handle -> the core's id
std::unordered_map<const void*, uint32_t> g_data_ids;  // game texture object (keen::TextureData*) -> the core's id
struct Ask {
    uint32_t handle, id, tries;
    const void* data;  // the texture's object, for one asked for by it (handle 0)
};
std::vector<Ask> g_asked;  // to copy at a seam, in order
uint32_t g_next = 0;
std::atomic<uint8_t> g_state[kMaxTextures];

// Copies made, waiting for the core to queue the frame whose fence A follows them (render thread only).
struct Copied {
    uint32_t id, width, height, mips, format;
    uint64_t handle;
    int64_t frame;
};
std::vector<Copied> g_copied;

std::atomic<uint64_t> g_sent{0}, g_no_view{0}, g_unusable{0}, g_failed{0}, g_bytes{0}, g_over{0}, g_retries{0};
uint64_t g_seam_ticks = 0, g_seam_max_ticks = 0, g_seams = 0;  // the copies' time on the render thread
HRESULT g_first_failure = S_OK;
std::mutex g_format_mutex;
std::unordered_map<uint32_t, uint64_t> g_formats_taken, g_formats_left;  // DXGI format -> textures

constexpr uint32_t kMaxSize = 256;    // the copy's largest mip, in texels
constexpr size_t kPerSeam = 8;        // textures copied a frame at most
constexpr uint32_t kViewTries = 120;  // seams a texture without a device view yet is asked again (streaming)

// The game texture's D3D11 view: get_dev_texture's object (a bitmap or a tracker pool's texture) holds it at +0x18,
// as rl_renderer::set_texture passes it to PSSetShaderResources.
bool dev_view(uint32_t handle, ID3D11ShaderResourceView** out) {
    __try {
        void* tex = nullptr;
        rfg::fn<void**(__cdecl*)(void**, uint32_t)>(rfg::rva::get_dev_texture)(&tex, handle);
        if (!tex) return false;
        *out = *reinterpret_cast<ID3D11ShaderResourceView**>(static_cast<uint8_t*>(tex) + rfg::off::TextureData_pShaderView);
        return *out != nullptr;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// The same from the texture's object itself.
bool data_view(const void* data, ID3D11ShaderResourceView** out) {
    __try {
        *out = *reinterpret_cast<ID3D11ShaderResourceView* const*>(static_cast<const uint8_t*>(data) + rfg::off::TextureData_pShaderView);
        return *out != nullptr;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool block_compressed(DXGI_FORMAT f) {
    return (f >= DXGI_FORMAT_BC1_TYPELESS && f <= DXGI_FORMAT_BC5_SNORM) || (f >= DXGI_FORMAT_BC6H_TYPELESS && f <= DXGI_FORMAT_BC7_UNORM_SRGB);
}

// The view formats the core samples as colour (four channels, unsigned normalized).
bool usable(DXGI_FORMAT f) {
    switch (f) {
        case DXGI_FORMAT_BC1_UNORM: case DXGI_FORMAT_BC1_UNORM_SRGB: case DXGI_FORMAT_BC2_UNORM: case DXGI_FORMAT_BC2_UNORM_SRGB:
        case DXGI_FORMAT_BC3_UNORM: case DXGI_FORMAT_BC3_UNORM_SRGB: case DXGI_FORMAT_BC7_UNORM: case DXGI_FORMAT_BC7_UNORM_SRGB:
        case DXGI_FORMAT_R8G8B8A8_UNORM: case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB: case DXGI_FORMAT_B8G8R8A8_UNORM:
        case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB: case DXGI_FORMAT_B8G8R8X8_UNORM: case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:
        case DXGI_FORMAT_B5G6R5_UNORM:
            return true;
        default:
            return false;
    }
}

uint64_t mip_bytes(DXGI_FORMAT f, uint32_t w, uint32_t h) {
    if (block_compressed(f)) {
        const uint64_t blocks = uint64_t((w + 3) / 4) * ((h + 3) / 4);
        return blocks * (f >= DXGI_FORMAT_BC1_TYPELESS && f <= DXGI_FORMAT_BC1_UNORM_SRGB ? 8 : 16);
    }
    return uint64_t(w) * h * (f == DXGI_FORMAT_B5G6R5_UNORM ? 2 : 4);
}

void fill_texture(uint8_t* dst, void* ctx) {
    const auto& c = *static_cast<const Copied*>(ctx);
    auto* r = reinterpret_cast<rfgrt_scene::TextureAdd*>(dst);
    memset(r, 0, sizeof(*r));
    r->h.type = rfgrt_scene::kTextureAdd;
    r->h.bytes = uint32_t(sizeof(*r));
    r->id = c.id;
    r->format = c.format;
    r->handle = c.handle;
    r->width = c.width;
    r->height = c.height;
    r->mips = c.mips;
}

enum class Copy { Done, NoView, Unusable, Failed };

// One texture: its mips from kMaxSize down into a shared copy, recorded on `ctx`, its handle duplicated into the core.
Copy copy_one(ID3D11Device* dev, ID3D11DeviceContext* ctx, uint32_t handle, uint32_t id, int64_t frame, const void* data) {
    ID3D11ShaderResourceView* view = nullptr;
    if (data ? !data_view(data, &view) : !dev_view(handle, &view)) return Copy::NoView;
    D3D11_SHADER_RESOURCE_VIEW_DESC vd{};
    view->GetDesc(&vd);
    ID3D11Resource* res = nullptr;
    view->GetResource(&res);
    ID3D11Texture2D* src = nullptr;
    if (res) {
        res->QueryInterface(IID_PPV_ARGS(&src));
        res->Release();
    }
    if (!src) return Copy::Unusable;
    D3D11_TEXTURE2D_DESC d{};
    src->GetDesc(&d);
    bool ok = vd.ViewDimension == D3D11_SRV_DIMENSION_TEXTURE2D && d.ArraySize == 1 && d.SampleDesc.Count == 1 &&
              !(d.MiscFlags & D3D11_RESOURCE_MISC_TEXTURECUBE) && usable(vd.Format) && d.Width && d.Height && d.MipLevels;
    // the first mip at most kMaxSize either way (block-compressed: whole blocks)
    uint32_t m0 = 0;
    while (ok && m0 + 1 < d.MipLevels && ((d.Width >> m0) > kMaxSize || (d.Height >> m0) > kMaxSize)) ++m0;
    const uint32_t w = d.Width >> m0 ? d.Width >> m0 : 1, h = d.Height >> m0 ? d.Height >> m0 : 1;
    if (ok && block_compressed(d.Format) && ((w & 3) || (h & 3))) ok = false;
    if (!ok) {
        {
            std::lock_guard<std::mutex> lock(g_format_mutex);
            ++g_formats_left[uint32_t(vd.Format)];
        }
        src->Release();
        return Copy::Unusable;
    }
    // the mips that stay whole blocks
    uint32_t mips = d.MipLevels - m0;
    if (block_compressed(d.Format))
        for (uint32_t i = 1; i < mips; ++i)
            if (((w >> i) & 3) || ((h >> i) & 3)) {
                mips = i;
                break;
            }
    D3D11_TEXTURE2D_DESC cd = d;
    cd.Width = w;
    cd.Height = h;
    cd.MipLevels = mips;
    cd.Usage = D3D11_USAGE_DEFAULT;
    cd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    cd.CPUAccessFlags = 0;
    cd.MiscFlags = D3D11_RESOURCE_MISC_SHARED_NTHANDLE | D3D11_RESOURCE_MISC_SHARED;
    ID3D11Texture2D* copy = nullptr;
    HRESULT hr = dev->CreateTexture2D(&cd, nullptr, &copy);
    if (FAILED(hr) || !copy) {
        if (g_first_failure == S_OK) g_first_failure = FAILED(hr) ? hr : E_FAIL;
        src->Release();
        return Copy::Failed;
    }
    uint64_t bytes = 0;
    for (uint32_t i = 0; i < mips; ++i) {
        ctx->CopySubresourceRegion(copy, i, 0, 0, 0, src, D3D11CalcSubresource(m0 + i, 0, d.MipLevels), nullptr);
        bytes += mip_bytes(d.Format, w >> i ? w >> i : 1, h >> i ? h >> i : 1);
    }
    src->Release();
    const uint64_t remote = rtlink::core_link().share_with_core(copy, &hr);
    // The core holds it through the handle from here on (D3D11 keeps it for the copies recorded until they are done).
    copy->Release();
    if (!remote) {
        if (g_first_failure == S_OK) g_first_failure = FAILED(hr) ? hr : E_FAIL;
        return Copy::Failed;
    }
    g_copied.push_back(Copied{id, w, h, mips, uint32_t(vd.Format), remote, frame});
    {
        std::lock_guard<std::mutex> lock(g_format_mutex);
        ++g_formats_taken[uint32_t(vd.Format)];
    }
    g_bytes += bytes;
    return Copy::Done;
}

// A material's constant by name (rl_material::get_constant_data), only where the material's shader has it: the game's
// lookup copies from before the constants when the name is not one of them (rl_shader_library::get_shader_const_index:
// -1), so its location is asked first.
bool constant(const uint8_t* material, const char* name, float* out, int count) {
    if (!*reinterpret_cast<const uint8_t* const*>(material + rfg::off::Material_data)) return false;
    using Loc = int(__thiscall*)(const uint8_t*, const char*);
    using Get = bool(__thiscall*)(const uint8_t*, float*, const char*, int);
    if (rfg::fn<Loc>(rfg::rva::Material_getConstantLocByName)(material, name) < 0) return false;
    return rfg::fn<Get>(rfg::rva::Material_getConstantDataByName)(material, out, name, count);
}

// OpenRFG64: the emitters (scene_ring.h kMaterialEmitter). Their shaders' handles from the shader library, once (by
// name: a name the library does not know gives what a made-up one gives, and matches nothing then).
std::atomic<float> g_emissive{0.0f}, g_glow{0.0f};
// OpenRFG64 GI.EffectGlow: the glowing effect surfaces (a force field's hexagons, scrolling energy) light the rays as the
// glow halos do (what a ray crossing one gathers), at their own strength: unlike a halo they are not turned toward the
// camera, so they light the ground and walls around them. Not made a point light (render/emitters.h): a wall of light
// has no middle to put one at (instances.cpp mesh_emission skips kMaterialArea).
std::atomic<float> g_effect_glow{0.0f};
// GI.SelfLit: a material at least this self-illuminated (Self_Illumination) is a solid emitter as well, its light
// GI.Emissive times its self-illumination: the screens, signs and lit panels, which use the game's ordinary shaders
// (in a level's first minutes only 1 rfg-lightsource material was read). 0: none.
std::atomic<float> g_self_lit{0.0f};
std::atomic<uint64_t> g_self_lit_materials{0};
std::atomic<bool> g_self_lit_logged{false};
constexpr const char* kSolidEmitters[] = {"rfg-lightsource"};
constexpr const char* kGlowEmitters[] = {"rfg-vfx-glow", "rfg-vfx-glow2", "rfg-vfx-light-cone"};
constexpr const char* kEffectEmitters[] = {"rfg-vfx-shield", "rfg-vfx-mask-scroll-a", "rfg-vfx-mask-scroll-b", "rfg-vfx-anim-fade"};
constexpr size_t kSolidCount = sizeof(kSolidEmitters) / sizeof(kSolidEmitters[0]);
constexpr size_t kGlowEnd = kSolidCount + sizeof(kGlowEmitters) / sizeof(kGlowEmitters[0]);
constexpr size_t kEmitterCount = kGlowEnd + sizeof(kEffectEmitters) / sizeof(kEffectEmitters[0]);
const char* emitter_name(size_t i) {
    return i < kSolidCount ? kSolidEmitters[i] : i < kGlowEnd ? kGlowEmitters[i - kSolidCount] : kEffectEmitters[i - kGlowEnd];
}
const char* emitter_setting(size_t i) { return i < kSolidCount ? "GI.Emissive" : i < kGlowEnd ? "GI.Glow" : "GI.EffectGlow"; }
float emitter_strength(size_t i) {
    return i < kSolidCount ? g_emissive.load() : i < kGlowEnd ? g_glow.load() : g_effect_glow.load();
}
uint32_t g_emitter_shaders[kEmitterCount];
std::once_flag g_emitters_looked;
std::atomic<uint64_t> g_emitter_materials[kEmitterCount];  // materials read, by emitter shader
std::atomic<uint32_t> g_emitter_logged{0};                 // by bit: the first of each emitter shader logged
// OpenRFG64: each core texture id's material shader (handle + 1, 0: not seen), for texture_shaders.txt in the run's
// folder: the Insert probe names a surface's texture id, and this names the shader behind it (the screens' shader, to
// make it a light)
std::atomic<uint32_t> g_texture_shader[kMaxTextures];
// and which of these maps (bits 0-15) and constants (bits 16-31) its material has, to find what makes a screen glow
constexpr const char* kTraitMaps[] = {"Glow_Map", "Illumination_Map", "Self_Illumination_Map", "Emissive_Map", "Specular_Map",
                                      "Normal_Map", "Detail_Map", "Decal_Map", "Environment_Map", "Mask_Map", "Alpha_Map",
                                      "Light_Map", "Base_Map", "Texture_Map", "Illum_Map", "Screen_Map"};
constexpr const char* kTraitConstants[] = {"Self_Illumination", "illum_cycle", "Illum_Cycle", "Self_Illumination_Color",
                                           "Glow_Color", "Emissive_Color", "Glow_Intensity", "Emissive", "Illumination",
                                           "Illum_Color", "Scroll_Rate", "UV_Scroll", "Diffuse_Map_ScrollU", "Diffuse_Map_ScrollV",
                                           "Anim_Rate", "Frame_Rate"};
static_assert(sizeof(kTraitMaps) / sizeof(kTraitMaps[0]) == 16 && sizeof(kTraitConstants) / sizeof(kTraitConstants[0]) == 16,
              "16 of each");
std::atomic<uint32_t> g_texture_traits[kMaxTextures];
// OpenRFG64: and, where its material was taken for an emitter, the light it gives the rays (0: none), to name the props
// that glow where the game draws them unlit (GI.SelfLit's materials)
std::atomic<float> g_texture_light[kMaxTextures];
// and its file name and frames (the bitmap manager's entry): the screens are told by name. Their materials are the
// buildings' ordinary ones, Self_Illumination 0, and the game drew them dark too: its flat fill made them look lit.
constexpr size_t kNameCap = 48;
char g_texture_name[kMaxTextures][kNameCap];
uint16_t g_texture_frames[kMaxTextures];
std::atomic<uint64_t> g_screen_materials{0};
// OpenRFG64 Reflections.GlossScale: a material's reflections' lobe exponent is its Specular_Power (the game clamps it to
// 0.1..128: rl_material_data_render.cpp) times this, clamped to kGlossMin..kGlossMax (MaterialEntry.gloss); 0: every
// material Reflections.Gloss. Below kGlossMin the lobe is too wide for one ray a pixel (noise the filter cannot hide).
std::atomic<float> g_gloss_scale{0.0f};
// OpenRFG64: rl_material_data::mat_flags (rl_material_defines.h: shader handle, name checksum, then the flags)
constexpr uint32_t kMatDataFlags = 0x08;
std::atomic<uint64_t> g_alpha_test_materials{0};  // materials read that are alpha-tested (kMaterialAlphaTest)
constexpr float kGlossMin = 8.0f, kGlossMax = 1024.0f;
// What the materials read carry (the log line in log_stats): Specular_Power by bucket (<1, 1-4, 4-8, 8-16, 16-32, 32-64,
// 64-128, 128 and over), how many have none, and how many bind a Specular_Map or a Gloss_Map.
std::atomic<uint64_t> g_spec_power_buckets[8];
std::atomic<uint64_t> g_spec_power_none{0}, g_spec_map{0}, g_gloss_map{0};
std::atomic<float> g_spec_power_min{1e30f}, g_spec_power_max{0.0f};

std::atomic<bool> g_screen_logged{false};
std::vector<std::string> g_screen_names;  // GI.Screens, lower case

// The texture's file name and frame count; false for a dynamic texture (bit 24) or one the bitmap manager has not got.
bool bitmap_info(int handle, char* name, size_t cap, uint32_t* frames) {
    name[0] = 0;
    *frames = 0;
    if (handle == -1 || (handle & 0x1000000) || !rfg::rva::bm_get_entry) return false;
    __try {
        using Get = uint8_t*(__cdecl*)(int, bool);
        const uint8_t* e = rfg::fn<Get>(rfg::rva::bm_get_entry)(handle, false);
        if (!e) return false;
        const char* s = *reinterpret_cast<const char* const*>(e + rfg::off::BitmapEntry_filename);
        if (s) {
            size_t i = 0;
            for (; i + 1 < cap && s[i]; ++i) name[i] = s[i];
            name[i] = 0;
        }
        const uint8_t* p = *reinterpret_cast<const uint8_t* const*>(e + rfg::off::BitmapEntry_peg);
        if (p) *frames = *reinterpret_cast<const uint16_t*>(p + rfg::off::PegEntry_frames);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        name[0] = 0;
        return false;
    }
}

bool is_screen(const char* name) {
    char low[kNameCap];
    size_t i = 0;
    for (; i + 1 < kNameCap && name[i]; ++i) low[i] = char(name[i] >= 'A' && name[i] <= 'Z' ? name[i] + 32 : name[i]);
    low[i] = 0;
    for (const std::string& k : g_screen_names)
        if (strstr(low, k.c_str())) return true;
    return false;
}
// The emitters' map, when Diffuse_Map is not one of their shader's textures (the names tried in turn).
constexpr const char* kEmitterMaps[] = {"Diffuse_Map", "Glow_Map", "Illumination_Map", "Self_Illumination_Map",
                                        "Emissive_Map", "Base_Map", "Texture_Map", "Light_Map"};

void look_up_emitters() {
    for (uint32_t& h : g_emitter_shaders) h = 0xFFFFFFFEu;
    __try {
        using Instance = uint8_t*(__cdecl*)();
        using Lookup = uint32_t(__thiscall*)(uint8_t*, const char*);
        uint8_t* lib = rfg::fn<Instance>(rfg::rva::ShaderLibrary_instance)();
        if (!lib) return;
        const Lookup lookup = rfg::fn<Lookup>(rfg::rva::ShaderLibrary_lookup);
        const uint32_t none = lookup(lib, "rfgrt-no-such-shader");
        for (size_t i = 0; i < kEmitterCount; ++i) {
            const uint32_t h = lookup(lib, emitter_name(i));
            g_emitter_shaders[i] = h == none ? 0xFFFFFFFEu : h;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        for (uint32_t& h : g_emitter_shaders) h = 0xFFFFFFFEu;
    }
}

// Which emitter shader `shader` is (an index into g_emitter_shaders), -1 none.
int emitter_of(uint32_t shader) {
    if (g_emissive.load() <= 0.0f && g_glow.load() <= 0.0f && g_effect_glow.load() <= 0.0f) return -1;
    std::call_once(g_emitters_looked, look_up_emitters);
    for (size_t i = 0; i < kEmitterCount; ++i)
        if (g_emitter_shaders[i] == shader) return int(i);
    return -1;
}

// OpenRFG64: the first of a material's textures (its rl_material_data's list as stored, the same on x86 and x64:
// num_textures u16 at 0x0C, the rl_texture_desc array's self-relative offset at 0x10, 0 or -1 none; each 0xC bytes,
// texture_handle first) whose file name holds `part` (`last`: the last such); -1 if none. The terrain's and the roads'
// shaders bind their textures by stage, not by sampler name, so get_texture_data("Diffuse_Map") finds nothing in them.
int texture_named(const uint8_t* d, const char* part, bool last = false) {
    int handles[16];
    uint32_t n = 0;
    __try {
        const uint32_t ntex = *reinterpret_cast<const uint16_t*>(d + 0x0C);
        const int32_t to = *reinterpret_cast<const int32_t*>(d + 0x10);
        if (to == 0 || to == -1) return -1;
        const uint8_t* t = d + 0x10 + to;
        for (; n < ntex && n < 16; ++n) handles[n] = *reinterpret_cast<const int32_t*>(t + n * 0xC);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
    int found = -1;
    for (uint32_t i = 0; i < n; ++i) {
        char name[kNameCap];
        uint32_t frames = 0;
        if (handles[i] != -1 && bitmap_info(handles[i], name, sizeof(name), &frames) && strstr(name, part)) {
            found = handles[i];
            if (!last) break;
        }
    }
    return found;
}

bool read_material(uint32_t handle, rfgrt_scene::MaterialEntry* out, int* diffuse, uint32_t* shader, uint32_t* traits) {
    __try {
        using Resolve = uint8_t*(__cdecl*)(uint32_t handle, bool);
        const uint8_t* m = rfg::fn<Resolve>(rfg::rva::resolve_material_handle)(handle, false);
        if (!m || material_data_unset(m)) return false;  // (unset: as the fault below would)
        using TextureByName = bool(__thiscall*)(const uint8_t*, int*, const char*);
        const TextureByName texture_by_name = rfg::fn<TextureByName>(rfg::rva::Material_getTextureDataByName);
        int tex = -1;
        if (texture_by_name(m, &tex, "Diffuse_Map")) *diffuse = tex;
        float v[4] = {};
        if (constant(m, "Diffuse_Color", v, 3)) memcpy(out->color, v, sizeof(float) * 3);
        if (constant(m, "Diffuse_Map_TilingU", v, 1)) out->tiling[0] = v[0];
        if (constant(m, "Diffuse_Map_TilingV", v, 1)) out->tiling[1] = v[0];
        if (constant(m, "Self_Illumination", v, 1)) out->self_illumination = v[0];
        // OpenRFG64: the reflections' sharpness, from the material's Specular_Power (Reflections.GlossScale)
        if (constant(m, "Specular_Power", v, 1) && v[0] == v[0]) {
            const float sp = v[0];
            const int b = sp < 1.0f ? 0 : sp < 4.0f ? 1 : sp < 8.0f ? 2 : sp < 16.0f ? 3 : sp < 32.0f ? 4 : sp < 64.0f ? 5 : sp < 128.0f ? 6 : 7;
            g_spec_power_buckets[b].fetch_add(1);
            for (float lo = g_spec_power_min.load(); sp < lo && !g_spec_power_min.compare_exchange_weak(lo, sp);) {}
            for (float hi = g_spec_power_max.load(); sp > hi && !g_spec_power_max.compare_exchange_weak(hi, sp);) {}
            const float scale = g_gloss_scale.load();
            if (scale > 0.0f && sp > 0.0f) {
                // the game clamps it to 0.1..128 when it loads the material (rl_material_data_render.cpp); the raw
                // constant goes up to 2500 (rfgrt.log), which made lamps mirror-sharp in a few materials
                const float e = (sp < 128.0f ? sp : 128.0f) * scale;
                out->gloss = e < kGlossMin ? kGlossMin : e > kGlossMax ? kGlossMax : e;
            }
        } else {
            g_spec_power_none.fetch_add(1);
        }
        {
            int t = -1;
            if (texture_by_name(m, &t, "Specular_Map") && t != -1) g_spec_map.fetch_add(1);
            t = -1;
            if (texture_by_name(m, &t, "Gloss_Map") && t != -1) g_gloss_map.fetch_add(1);
        }
        for (uint32_t i = 0; i < 16; ++i) {  // (texture_shaders.txt)
            int t = -1;
            float c[4] = {};
            if (texture_by_name(m, &t, kTraitMaps[i]) && t != -1) *traits |= 1u << i;
            if (constant(m, kTraitConstants[i], c, 1)) *traits |= 1u << (16 + i);
        }
        // OpenRFG64: an emitter's light, from its own map when it has no Diffuse_Map (the first of kEmitterMaps it has)
        const uint8_t* d = *reinterpret_cast<const uint8_t* const*>(m + rfg::off::Material_data);
        if (d) *shader = *reinterpret_cast<const uint32_t*>(d + rfg::off::MaterialData_shader);
        // OpenRFG64: alpha-tested (kMaterialAlphaTest): rl_material_data::mat_flags (+0x08) 0x02, the alpha test unless
        // 0x10 (rl_renderer.cpp), and not transparent (0x01: glass keeps its own way through)
        if (d && (*reinterpret_cast<const uint32_t*>(d + kMatDataFlags) & 0x13u) == 0x02u) {
            out->flags |= rfgrt_scene::kMaterialAlphaTest;
            g_alpha_test_materials.fetch_add(1);
        }
        // OpenRFG64: no Diffuse_Map by name (the roads' rl_terrain_road_layer2/3/4 bind theirs by stage): the last
        // texture named as a diffuse map (..._d.tga): a road material's layers are the terrain's (stages 4..) then the
        // road's own, last (the first, the terrain's base sand, made the road a pale band in mirrors)
        if (*diffuse == -1 && d) *diffuse = texture_named(d, "_d.", true);
        const int e = d ? emitter_of(*shader) : -1;
        if (e >= 0) {
            const char* map = *diffuse != -1 ? "Diffuse_Map" : nullptr;
            for (const char* name : kEmitterMaps) {
                if (map) break;
                int t = -1;
                if (texture_by_name(m, &t, name) && t != -1) {
                    *diffuse = t;
                    map = name;
                }
            }
            const float strength = emitter_strength(size_t(e));
            if (strength > 0.0f) {
                out->flags |= rfgrt_scene::kMaterialEmitter | (size_t(e) >= kGlowEnd ? rfgrt_scene::kMaterialArea : 0u);
                out->self_illumination = strength;
            }
            g_emitter_materials[e].fetch_add(1);
            const uint32_t bit = 1u << e;
            if (!(g_emitter_logged.fetch_or(bit) & bit))
                LOG("textures: the first %s material: its map %s, colour (%.2f %.2f %.2f), light %.2f for the rays (%s)",
                    emitter_name(size_t(e)), map ? map : "none found", out->color[0], out->color[1], out->color[2], strength,
                    emitter_setting(size_t(e)));
        } else if (g_self_lit.load() > 0.0f && g_emissive.load() > 0.0f && *diffuse != -1 &&
                   out->self_illumination >= g_self_lit.load() && out->self_illumination < 64.0f) {
            out->flags |= rfgrt_scene::kMaterialEmitter;
            out->self_illumination = g_emissive.load() * (out->self_illumination < 1.0f ? out->self_illumination : 1.0f);
            g_self_lit_materials.fetch_add(1);
            if (!g_self_lit_logged.exchange(true))
                LOG("textures: the first self-illuminated material taken for an emitter (GI.SelfLit %.2f): shader 0x%08X, "
                    "colour (%.2f %.2f %.2f), light %.2f for the rays",
                    g_self_lit.load(), d ? *reinterpret_cast<const uint32_t*>(d + rfg::off::MaterialData_shader) : 0u,
                    out->color[0], out->color[1], out->color[2], out->self_illumination);
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

}  // namespace

void set_enabled(bool on) { g_enabled = on; }
bool enabled() { return g_enabled.load(); }
void set_screens(const std::string& names) {
    g_screen_names.clear();
    std::string cur;
    for (size_t i = 0; i <= names.size(); ++i) {
        const char ch = i < names.size() ? names[i] : ',';
        if (ch == ',') {
            while (!cur.empty() && cur.back() == ' ') cur.pop_back();
            if (!cur.empty()) g_screen_names.push_back(cur);
            cur.clear();
        } else if (ch != ' ' || !cur.empty()) {
            cur += char(ch >= 'A' && ch <= 'Z' ? ch + 32 : ch);
        }
    }
    LOG("textures: screens that give off light (GI.Screens): %zu names", g_screen_names.size());
}

void set_gloss(double scale) {
    g_gloss_scale = float(scale > 0.0 && std::isfinite(scale) ? (scale < 64.0 ? scale : 64.0) : 0.0);
}

void set_emission(double emissive, double glow, double self_lit, double effect_glow) {
    g_emissive = float(emissive > 0.0 ? (emissive < 256.0 ? emissive : 256.0) : 0.0);
    g_glow = float(glow > 0.0 ? (glow < 256.0 ? glow : 256.0) : 0.0);
    g_effect_glow = float(effect_glow > 0.0 ? (effect_glow < 256.0 ? effect_glow : 256.0) : 0.0);
    g_self_lit = float(self_lit > 0.0 ? self_lit : 0.0);
}

uint32_t id_of(uint32_t handle) {
    if (handle == kNone || !g_enabled.load()) return kNone;
    std::lock_guard<std::mutex> lock(g_mutex);
    auto it = g_ids.find(handle);
    if (it != g_ids.end()) return it->second;
    if (g_next >= kMaxTextures) {
        ++g_over;
        return g_ids[handle] = kNone;
    }
    const uint32_t id = g_next++;
    g_ids[handle] = id;
    g_state[id] = kPending;
    g_asked.push_back(Ask{handle, id, 0, nullptr});
    return id;
}

uint32_t id_of_data(const void* data) {
    if (!data || !g_enabled.load()) return kNone;
    std::lock_guard<std::mutex> lock(g_mutex);
    auto it = g_data_ids.find(data);
    if (it != g_data_ids.end()) return it->second;
    if (g_next >= kMaxTextures) {
        ++g_over;
        return g_data_ids[data] = kNone;
    }
    const uint32_t id = g_next++;
    g_data_ids[data] = id;
    g_state[id] = kPending;
    g_asked.push_back(Ask{0, id, 0, data});
    return id;
}

bool strip_tiles(int handle, uint32_t* columns, uint32_t* rows) {
    *columns = *rows = 1;
    if (handle == -1 || (handle & 0x1000000) || !rfg::rva::bm_get_entry || !rfg::off::PegEntry_flags ||
        !rfg::off::PegEntry_tilesWide || !rfg::off::PegEntry_tilesHigh)
        return false;
    __try {
        using Get = uint8_t*(__cdecl*)(int, bool);
        const uint8_t* e = rfg::fn<Get>(rfg::rva::bm_get_entry)(handle, false);
        const uint8_t* p = e ? *reinterpret_cast<const uint8_t* const*>(e + rfg::off::BitmapEntry_peg) : nullptr;
        if (!p) return false;
        if (*reinterpret_cast<const uint16_t*>(p + rfg::off::PegEntry_flags) & 0x100) {  // the peg flag of animation strips
            const uint16_t w = *reinterpret_cast<const uint16_t*>(p + rfg::off::PegEntry_tilesWide);
            const uint16_t h = *reinterpret_cast<const uint16_t*>(p + rfg::off::PegEntry_tilesHigh);
            *columns = w ? w : 1u;
            *rows = h ? h : 1u;
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *columns = *rows = 1;
        return false;
    }
}

bool data_size(const void* data, uint32_t* width, uint32_t* height) {
    ID3D11ShaderResourceView* view = nullptr;
    if (!data || !data_view(data, &view)) return false;
    ID3D11Resource* res = nullptr;
    view->GetResource(&res);
    ID3D11Texture2D* tex = nullptr;
    if (res) {
        res->QueryInterface(IID_PPV_ARGS(&tex));
        res->Release();
    }
    if (!tex) return false;
    D3D11_TEXTURE2D_DESC d{};
    tex->GetDesc(&d);
    tex->Release();
    *width = d.Width;
    *height = d.Height;
    return d.Width && d.Height;
}

State state(uint32_t id) { return id < kMaxTextures ? State(g_state[id].load()) : kFailed; }

const uint8_t* material_data(const uint8_t* m) {
    const uint8_t* d = *reinterpret_cast<const uint8_t* const*>(m + rfg::off::Material_data);
    return reinterpret_cast<uintptr_t>(d) < 0x100000 ? nullptr : d;
}

bool material_data_unset(const uint8_t* m) {
    const uint8_t* d = *reinterpret_cast<const uint8_t* const*>(m + rfg::off::Material_data);
    return d && !material_data(m);
}

uint32_t terrain_colour(uint32_t material_handle) {
    int comb = -1;
    __try {
        using Resolve = uint8_t*(__cdecl*)(uint32_t handle, bool);
        const uint8_t* m = rfg::fn<Resolve>(rfg::rva::resolve_material_handle)(material_handle, false);
        const uint8_t* d = m ? material_data(m) : nullptr;
        if (d) comb = texture_named(d, "comb.");
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        comb = -1;
    }
    return comb == -1 ? kNone : id_of(uint32_t(comb));
}

bool material_entry(uint32_t material_handle, rfgrt_scene::MaterialEntry* out) {
    *out = rfgrt_scene::MaterialEntry{};
    out->texture = kNone;
    out->tiling[0] = out->tiling[1] = 1.0f;
    out->color[0] = out->color[1] = out->color[2] = 1.0f;
    int diffuse = -1;
    uint32_t shader = 0xFFFFFFFFu, traits = 0;
    if (!read_material(material_handle, out, &diffuse, &shader, &traits)) return false;
    if (diffuse != -1) out->texture = id_of(uint32_t(diffuse));
    char name[kNameCap];
    uint32_t frames = 0;
    bitmap_info(diffuse, name, kNameCap, &frames);
    // OpenRFG64: a screen (by its picture's name, or a picture of more than one frame: the animated ones, which no
    // name list caught) gives off light, half a light-source material's (GI.Emissive). Not while the screens' particles
    // light the rays (GI.ScreenLight: screen_quads): their light follows what the screen shows, where this one is the
    // texture's, steady and 10 to 60 times what the game draws the screen with (probes of metal_wksgj001/wkjhy001: 0.04 to
    // 0.22 drawn, 1.2 to 3.0 traced), so it drowned their changing picture out.
    if (name[0] && (is_screen(name) || frames > 1) && !screen_quads::enabled() && !(out->flags & rfgrt_scene::kMaterialEmitter) &&
        g_emissive.load() > 0.0f && g_self_lit.load() > 0.0f) {
        out->flags |= rfgrt_scene::kMaterialEmitter;
        out->self_illumination = g_emissive.load() * 0.5f;
        g_screen_materials.fetch_add(1);
        if (!g_screen_logged.exchange(true))
            LOG("textures: the first screen taken for an emitter (by its texture's name, %s; %u frames): light %.2f for "
                "the rays", name, frames, out->self_illumination);
    }
    if (out->texture < kMaxTextures && shader != 0xFFFFFFFFu) {
        if (!g_texture_name[out->texture][0]) memcpy(g_texture_name[out->texture], name, kNameCap);
        g_texture_frames[out->texture] = uint16_t(frames);
        g_texture_traits[out->texture].store(traits);
        g_texture_shader[out->texture].store(shader + 1u);
        g_texture_light[out->texture].store((out->flags & rfgrt_scene::kMaterialEmitter) ? out->self_illumination : 0.0f);
    }
    return true;
}

void on_seam(ID3D11Device* dev, ID3D11DeviceContext* ctx, int64_t frame, int64_t core_queued) {
    if (!dev || !ctx || !g_enabled.load()) return;
    const int64_t t0 = session::qpc();
    rtlink::Link& link = rtlink::core_link();
    // the copies the core can take now: it has queued the frame whose fence A came after them
    size_t kept = 0;
    for (size_t i = 0; i < g_copied.size(); ++i) {
        Copied& c = g_copied[i];
        bool done = false;
        if (c.frame <= core_queued) {
            if (link.ring_write(sizeof(rfgrt_scene::TextureAdd), &fill_texture, &c, 0)) {
                g_state[c.id] = kSent;
                ++g_sent;
                done = true;
            } else if (link.ring_stalled() || link.dead()) {
                g_state[c.id] = kFailed;
                ++g_failed;
                done = true;  // (its handle is left in the core's process: it ends with it)
            }
        }
        if (!done) g_copied[kept++] = c;
    }
    g_copied.resize(kept);
    // then a few more copies, for a later seam
    std::vector<Ask> batch;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        const size_t n = g_asked.size() < kPerSeam ? g_asked.size() : kPerSeam;
        batch.assign(g_asked.begin(), g_asked.begin() + ptrdiff_t(n));
        g_asked.erase(g_asked.begin(), g_asked.begin() + ptrdiff_t(n));
    }
    std::vector<Ask> again;
    for (const Ask& a : batch) {
        switch (copy_one(dev, ctx, a.handle, a.id, frame, a.data)) {
            case Copy::Done: break;
            case Copy::NoView:
                if (a.tries + 1 < kViewTries) {  // not streamed in yet: later
                    again.push_back(Ask{a.handle, a.id, a.tries + 1, a.data});
                    ++g_retries;
                } else {
                    g_state[a.id] = kFailed;
                    ++g_no_view;
                }
                break;
            case Copy::Unusable:
                g_state[a.id] = kFailed;
                ++g_unusable;
                break;
            case Copy::Failed:
                g_state[a.id] = kFailed;
                ++g_failed;
                break;
        }
    }
    if (!again.empty()) {
        std::lock_guard<std::mutex> lock(g_mutex);
        g_asked.insert(g_asked.end(), again.begin(), again.end());
    }
    if (!batch.empty() || kept) {
        const uint64_t ticks = uint64_t(session::qpc() - t0);
        g_seam_ticks += ticks;
        if (ticks > g_seam_max_ticks) g_seam_max_ticks = ticks;
        ++g_seams;
    }
}

void on_core_stop() {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_ids.clear();
    g_data_ids.clear();
    g_asked.clear();
    g_next = 0;
    for (auto& s : g_state) s.store(kUnknown);
    g_copied.clear();  // (the render thread's: idle here, path tracing off and its frame work finished)
}

void log_material_layout(const char* what, uint32_t handle) {
    char line[1024];
    int at = 0;
    struct Tex {
        int handle;
        uint32_t stage;
    } tex[16] = {};
    float rows[12][4] = {};
    uint32_t shader = 0, flags = 0, ntex = 0, nconst = 0;
    bool ok = false;
    __try {
        using Resolve = uint8_t*(__cdecl*)(uint32_t handle, bool);
        const uint8_t* m = rfg::fn<Resolve>(rfg::rva::resolve_material_handle)(handle, false);
        const uint8_t* d = m ? material_data(m) : nullptr;
        if (d) {
            // rl_material_data: shader_handle 0x00, mat_flags 0x08, num_textures (u16) 0x0C, num_constants (u8) 0x0E,
            // textures 0x10 and constant_block 0x18 (self-relative offsets; textures 0 or -1: none)
            shader = *reinterpret_cast<const uint32_t*>(d + rfg::off::MaterialData_shader);
            flags = *reinterpret_cast<const uint32_t*>(d + rfg::off::MaterialData_flags);
            ntex = *reinterpret_cast<const uint16_t*>(d + 0x0C);
            nconst = d[0x0E];
            const int32_t to = *reinterpret_cast<const int32_t*>(d + 0x10);
            if (to != 0 && to != -1) {
                const uint8_t* t = d + 0x10 + to;  // rl_texture_desc (0xC): texture_handle, name_checksum, data
                for (uint32_t i = 0; i < ntex && i < 16; ++i) {
                    tex[i].handle = *reinterpret_cast<const int32_t*>(t + i * 0xC);
                    tex[i].stage = *reinterpret_cast<const uint32_t*>(t + i * 0xC + 8) & 0xFu;
                }
            }
            const int32_t co = *reinterpret_cast<const int32_t*>(d + 0x18);
            if (co != -1) {
                const float* c = reinterpret_cast<const float*>(d + 0x18 + co);
                for (uint32_t i = 0; i < nconst && i < 12; ++i) memcpy(rows[i], c + i * 4, sizeof(rows[i]));
            }
            ok = true;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ok = false;
    }
    if (!ok) {
        LOG("textures: probe: %s material %08X: not readable", what, handle);
        return;
    }
    LOG("textures: probe: %s material %08X: shader %08X, flags %08X, %u textures, %u constant rows", what, handle, shader, flags,
        ntex, nconst);
    for (uint32_t i = 0; i < ntex && i < 16; ++i) {
        char name[kNameCap];
        uint32_t frames = 0;
        bitmap_info(tex[i].handle, name, sizeof(name), &frames);
        UINT w = 0, h = 0, fmt = 0;
        ID3D11ShaderResourceView* v = nullptr;
        if (tex[i].handle != -1 && dev_view(uint32_t(tex[i].handle), &v)) {
            ID3D11Resource* r = nullptr;
            v->GetResource(&r);
            ID3D11Texture2D* t2 = nullptr;
            if (r && SUCCEEDED(r->QueryInterface(__uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&t2)))) {
                D3D11_TEXTURE2D_DESC td;
                t2->GetDesc(&td);
                w = td.Width;
                h = td.Height;
                fmt = UINT(td.Format);
                t2->Release();
            }
            if (r) r->Release();
        }
        LOG("textures: probe:   texture %u: stage %u, handle %08X, %s, %ux%u, format %u", i, tex[i].stage, uint32_t(tex[i].handle),
            name[0] ? name : "(no name)", w, h, fmt);
    }
    for (uint32_t i = 0; i < nconst && i < 12; ++i) {
        at += snprintf(line + at, sizeof(line) - size_t(at), "%s[%u] (%.4g %.4g %.4g %.4g)", i ? ", " : "", i, rows[i][0],
                       rows[i][1], rows[i][2], rows[i][3]);
        if (at >= int(sizeof(line)) - 1) break;
    }
    if (nconst) LOG("textures: probe:   constants %s", line);
}

void log_stats() {
    if (!g_enabled.load()) return;
    size_t asked = 0, known = 0;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        asked = g_asked.size();
        known = g_ids.size();
    }
    LOG("textures: %zu of the materials' diffuse maps named, %llu sent to the core (%.1f MB, mips from %u texels down), %zu "
        "to copy, %zu copied and waiting for the core's frame; left out: no device view %llu (%llu asked again), a format or "
        "shape not taken %llu, failed %llu (first 0x%08lX), past the table's %u %llu; the copies took %.2f ms a frame over %llu "
        "frames, at most %.2f ms",
        known, static_cast<unsigned long long>(g_sent.load()), g_bytes.load() / 1048576.0, kMaxSize, asked, g_copied.size(),
        static_cast<unsigned long long>(g_no_view.load()), static_cast<unsigned long long>(g_retries.load()),
        static_cast<unsigned long long>(g_unusable.load()), static_cast<unsigned long long>(g_failed.load()),
        static_cast<unsigned long>(g_first_failure), kMaxTextures, static_cast<unsigned long long>(g_over.load()),
        g_seams ? session::ticks_to_ms(int64_t(g_seam_ticks)) / double(g_seams) : 0.0, static_cast<unsigned long long>(g_seams),
        session::ticks_to_ms(int64_t(g_seam_max_ticks)));
    std::string taken, left;
    std::lock_guard<std::mutex> lock(g_format_mutex);
    for (const auto& [f, n] : g_formats_taken) taken += (taken.empty() ? "" : ", ") + std::to_string(f) + ": " + std::to_string(n);
    for (const auto& [f, n] : g_formats_left) left += (left.empty() ? "" : ", ") + std::to_string(f) + ": " + std::to_string(n);
    LOG("textures: their view formats (DXGI) taken {%s}, left out {%s}", taken.empty() ? "none" : taken.c_str(),
        left.empty() ? "none" : left.c_str());
    std::string emitters;
    for (size_t i = 0; i < kEmitterCount; ++i)
        emitters += std::string(i ? ", " : "") + emitter_name(i) + " " + std::to_string(g_emitter_materials[i].load());
    LOG("textures: emitters' materials read (light for the rays: GI.Emissive %.2f, GI.Glow %.2f, GI.EffectGlow %.2f): %s, "
        "self-illuminated (GI.SelfLit %.2f) %llu, screens (by name) %llu", g_emissive.load(), g_glow.load(), g_effect_glow.load(),
        emitters.c_str(), g_self_lit.load(),
        (unsigned long long)g_self_lit_materials.load(), (unsigned long long)g_screen_materials.load());
    {
        std::string buckets;
        const char* names[8] = {"<1", "1-4", "4-8", "8-16", "16-32", "32-64", "64-128", "128+"};
        for (int i = 0; i < 8; ++i)
            buckets += std::string(i ? ", " : "") + names[i] + " " + std::to_string(g_spec_power_buckets[i].load());
        const float lo = g_spec_power_min.load(), hi = g_spec_power_max.load();
        LOG("textures: materials' Specular_Power (Reflections.GlossScale %.3f: lobe = power x scale, %.0f..%.0f): {%s}, "
            "min %.2f max %.2f, none %llu; with a Specular_Map %llu, a Gloss_Map %llu; alpha-tested (shadows through "
            "their holes) %llu",
            g_gloss_scale.load(), kGlossMin, kGlossMax, buckets.c_str(), lo > hi ? 0.0f : lo, hi,
            (unsigned long long)g_spec_power_none.load(), (unsigned long long)g_spec_map.load(),
            (unsigned long long)g_gloss_map.load(), (unsigned long long)g_alpha_test_materials.load());
    }
    FILE* t = nullptr;
    if (_wfopen_s(&t, (session::run_dir() + L"\\texture_shaders.txt").c_str(), L"w") == 0 && t) {
        fprintf(t, "core texture id -> the material shader (handle) it was last read with\n");
        for (uint32_t i = 0; i < kMaxTextures; ++i)
            if (const uint32_t s = g_texture_shader[i].load()) {
                const uint32_t traits = g_texture_traits[i].load();
                fprintf(t, "texture %u (%s, %u frames): shader 0x%08X;", i, g_texture_name[i][0] ? g_texture_name[i] : "?",
                        unsigned(g_texture_frames[i]), s - 1u);
                for (uint32_t b = 0; b < 32; ++b)
                    if (traits & (1u << b)) fprintf(t, " %s", b < 16 ? kTraitMaps[b] : kTraitConstants[b - 16]);
                if (const float light = g_texture_light[i].load(); light > 0.0f) fprintf(t, "; EMITTER light %.2f", light);
                fprintf(t, "\n");
            }
        fclose(t);
    }
}

}  // namespace textures
