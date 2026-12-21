#include "render/particle_lights.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <initializer_list>
#include <string>
#include <vector>

#include <windows.h>

#include "core/active.h"
#include "core/config.h"
#include "core/log.h"
#include "core/session.h"
#include "game/rfg.h"
#include "hooks/binding.h"
#include "hooks/hooks.h"
#include "mirror/screen_quads.h"
#include "mirror/textures.h"
#include "render/emitters.h"

namespace particle_lights {
namespace {

// rl_particle_material_data::flags; render/sky_particles.cpp's tag for the particles drawn with the sky; ours for the
// particles of Particles.NoLightEffects' effects (the game uses 0x1-0x400)
constexpr int kAdditive = 0x2, kSubtractive = 0x4, kDistortion = 0x8, kAlwaysOnTop = 0x80, kWithSky = 0x20000000,
              kLeftOut = 0x40000000;
constexpr int kNoLight = kSubtractive | kDistortion | kAlwaysOnTop | kWithSky | kLeftOut;
// rl_renderable_particles::flags_e
constexpr uint32_t kLocalSpaceEmission = 0x2, kIterative = 0x8;
constexpr int kBillboard = 0;    // rl_particle_base::RENDER_TYPE_BILLBOARD
constexpr int kDrawnMost = 499;  // the game draws at most 499 particles of an emitter a frame (rl_particle_renderer::render)
constexpr int kSamples = 128;    // of which at most this many are read, spread over all of them
constexpr int kScreenQuadsMost = 64;  // a screen's sprites handed over an emitter (VOM's: a sprite a layer, 64 at most)
// et_ptr_offset: OpenRFG64 keeps a target more than 2 GB away in its far table, from this value on (endian_type.inl)
constexpr int32_t kFarOffsets = 0x7F000000;
// Their light's scale at Particles.LightBrightness 1: as bright as VOM's particles' and coronas' (rl_particle_renderer.cpp)
constexpr float kParticleLight = 3.0f, kCoronaLight = 2.0f;
// A light reaches as far as its light over the distance squared stays above this, within [kReachMin, kReachMax] metres
constexpr float kReachCut = 0.02f, kReachMin = 3.0f, kReachMax = 32.0f;

bool g_particles = false, g_coronas = false, g_own_lights_off = false, g_screens = false;
float g_brightness = 1.0f;
std::vector<std::string> g_left_out;  // Particles.NoLightEffects, lower case

using CoronaFn = void(__thiscall*)(void*, void*, void*, void*, int);
using UpdateLightsFn = void(__thiscall*)(void*);
using SetVisibleFn = void(__thiscall*)(void*, bool);
using EtTargetFn = const void*(__cdecl*)(const void*);
CoronaFn o_corona = nullptr;
UpdateLightsFn o_update_lights = nullptr;
EtTargetFn g_et_target = nullptr;  // OpenRFG64's openrfg_et_ptr_target, where the program exports it

std::atomic<uint64_t> g_emitters{0}, g_read{0}, g_out{0}, g_corona_count{0}, g_effects_off{0}, g_screen_emitters{0},
    g_screen_quads{0}, g_screen_pictures{0};
std::atomic<uint32_t> g_effects_left_out{0};
std::atomic<bool> g_told{false}, g_screen_told{false};

float luminance(const float c[3]) { return 0.2126f * c[0] + 0.7152f * c[1] + 0.0722f * c[2]; }
float clamp01(float v) { return v > 0.0f ? (v < 1.0f ? v : 1.0f) : 0.0f; }  // (NaN: 0)

// How much of a particle's colour is its own light (the header: its additive key's share, smoothly from 0.3 to 0.7).
float added(bool additive, float key) {
    if (additive) return 1.0f;
    const float t = clamp01((key - 0.3f) / 0.4f);
    return t * t * (3.0f - 2.0f * t);
}

float reach(const float color[3]) {
    const float r = std::sqrt(std::max(luminance(color), 0.0f) / kReachCut);
    return r > kReachMin ? (r < kReachMax ? r : kReachMax) : kReachMin;
}

bool all_set(std::initializer_list<uint32_t> values) {
    for (uint32_t v : values)
        if (!v) return false;
    return true;
}

// Whether an effect's name holds one of Particles.NoLightEffects' parts.
bool left_out(const char* name) {
    std::string lower;
    for (const char* p = name; *p && lower.size() < 256; ++p) lower += char(tolower(uint8_t(*p)));
    for (const std::string& part : g_left_out)
        if (lower.find(part) != std::string::npos) return true;
    return false;
}

// rl_particle_renderer::render_corona_internal(renderer, camera, rl_corona_instance*, phase): one of a corona's three
// phases; the first (0) draws it, the other two are its occlusion queries. rfg.exe's particle passes call it for each
// phase themselves (its render(renderer, camera, corona) overload, which does, is never called there); OpenRFG64's
// through that overload.
void __fastcall d_corona(RFG_THIS(void*, self), void* renderer, void* camera, void* instance, int phase) {
    if (phase == 0 && instance && g_coronas && emitters::enabled() && active::on() &&
        !rfg::field<bool>(instance, rfg::off::Corona_infiniteDepth)) {
        const float* c = &rfg::field<float>(instance, rfg::off::Corona_colorStart);
        const float k = std::max(rfg::field<float>(instance, rfg::off::Corona_intensityScale), 0.0f) * clamp01(c[3]) *
                        clamp01(rfg::field<float>(instance, rfg::off::Corona_opacity)) * kCoronaLight * g_brightness;
        const float color[3] = {c[0] * c[0] * k, c[1] * c[1] * k, c[2] * c[2] * k};
        const float radius = std::clamp(rfg::field<float>(instance, rfg::off::Corona_radiusStart) * 0.1f, 0.05f, 1.0f);
        if (std::isfinite(luminance(color)) && std::isfinite(radius)) {
            emitters::push(&rfg::field<float>(instance, rfg::off::Corona_position), color, radius, reach(color), instance,
                           rfg::field<int>(instance, rfg::off::Corona_texture));
            g_corona_count.fetch_add(1, std::memory_order_relaxed);
        }
    }
    o_corona(self, renderer, camera, instance, phase);
}

// Whether the path tracer lights the effect (its template's vfx_data) through its particles or its coronas.
bool lit_by_particles(uint8_t* data) {
    if (g_coronas && rfg::field<int>(data, rfg::off::VfxData_numCoronas) > 0) return true;
    if (!g_particles) return false;
    const int count = rfg::field<int>(data, rfg::off::VfxData_numEmitters);
    auto* emitters = rfg::field<uint8_t*>(data, rfg::off::VfxData_emitters);
    if (!emitters || count <= 0 || count > 1024) return false;
    for (int i = 0; i < count; ++i) {
        uint8_t* e = emitters + size_t(i) * rfg::off::VfxEmitter_size;
        const int flags = rfg::field<int>(e + rfg::off::VfxEmitter_material, rfg::off::ParticleMaterial_flags);
        if ((flags & kNoLight) || rfg::field<bool>(e, rfg::off::VfxEmitter_alwaysOnTop)) continue;
        if (flags & kAdditive) return true;
        // its particles' key: an iterative one's follows its keys only with use_additive_key_value (0 without); the
        // shader's along its life (their mid-life key read for them: particles())
        float key = rfg::field<float>(e, rfg::off::VfxEmitter_additiveKeyMidA);
        if (rfg::field<bool>(e, rfg::off::VfxEmitter_isIterative))
            key = rfg::field<bool>(e, rfg::off::VfxEmitter_useAdditiveKey)
                      ? std::max({rfg::field<float>(e, rfg::off::VfxEmitter_additiveKeyStart), key,
                                  rfg::field<float>(e, rfg::off::VfxEmitter_additiveKeyMidB),
                                  rfg::field<float>(e, rfg::off::VfxEmitter_additiveKeyEnd)})
                      : 0.0f;
        if (added(false, key) >= 0.5f) return true;  // mostly added light
    }
    return false;
}

// vfx_effect::update_dynamic_lights(): the effect's lights follow their keys. An effect the particles light keeps them off.
void __fastcall d_update_lights(RFG_THIS(void*, self)) {
    if (self && g_own_lights_off && emitters::enabled() && active::on()) {
        auto* tmpl = rfg::field<uint8_t*>(self, rfg::off::VfxEffect_template);
        auto* data = tmpl ? rfg::field<uint8_t*>(tmpl, rfg::off::VfxTemplate_data) : nullptr;
        if (data && lit_by_particles(data)) {
            uint8_t* first = rfg::field<uint8_t*>(static_cast<uint8_t*>(self) + rfg::off::VfxEffect_lights, rfg::off::LightLinks_head);
            int n = 0;
            for (uint8_t* light = first; light && n < 64;) {  // (a ring: its last links back to its first)
                rfg::fn<SetVisibleFn>(rfg::rva::rl_light__set_is_visible)(light, false);
                ++n;
                light = rfg::field<uint8_t*>(light, rfg::off::Light_next);
                if (light == first) break;
            }
            if (n) g_effects_off.fetch_add(1, std::memory_order_relaxed);
            return;
        }
    }
    o_update_lights(self);
}

// An et_ptr_offset field's target (self-relative; 0 or -1: none). OpenRFG64's own resolver where the program exports it:
// on x64 such a field may hold an index into its far table instead (from kFarOffsets on), which only the program reads.
uint8_t* et_target(uint8_t* field) {
    const int32_t offset = *reinterpret_cast<const int32_t*>(field);
    if (offset == 0 || offset == -1) return nullptr;
    if (g_et_target) return static_cast<uint8_t*>(const_cast<void*>(g_et_target(field)));
    return offset < kFarOffsets ? field + offset : nullptr;
}

// A screen's emitter (Particles.NoLightEffects' effects: layers of large sprites whose picture is in their bitmaps), as
// rl_particle_renderer::render is about to draw it: each iterative billboard to the path tracer as a quad of its picture,
// as VOM's particle renderer hands it (rl_particle_renderer.cpp, rl_rt_screens_capture): placed as
// rl_particle_standard_billboard's vertex shader places it, about the eye orientation it is drawn with (its alternate
// view's, else the camera's): its corner at (u, v) the particle's position + (u - 0.5) width A + (v - 0.5) length B,
// A = cos(turn) right + sin(turn) up, B = sin(turn) right - cos(turn) up; its bitmap the material's first texture (on its
// own stage), its rectangle the animation frame's (frame int((rate x age + random frame) x frames) mod frames of the
// strip's tiles, age its share of its life, clamped); its colour the particle's with the effect's tint by the emitter's
// share of it, its alpha the particle's x the effect's opacity (the shaders, without the sun's and the ambient's shares:
// its own light). The path tracer lights the rays and the fog with them (GI.ScreenLight; mirror/screen_quads.h).
void screen(void* camera, void* instance, uint8_t* renderable, uint8_t* material, int material_flags) {
    using namespace rfg::off;
    const uint32_t flags = rfg::field<uint32_t>(renderable, Particles_flags);
    if (!(flags & kIterative) || rfg::field<int>(renderable, Particles_type) != kBillboard) return;
    uint8_t* list = static_cast<uint8_t*>(instance) + ParticlesInstance_iterative;
    uint8_t* first = rfg::field<uint8_t*>(list, ParticleList_data);
    const int count = std::min(rfg::field<int>(list, ParticleList_count), kDrawnMost);
    if (!first || count <= 0) return;
    const float* eye = rfg::field<bool>(instance, ParticlesInstance_hasAlternateView)
                           ? &rfg::field<float>(instance, ParticlesInstance_alternateView)
                       : camera ? &rfg::field<float>(camera, Entity_worldMatrix)
                                : nullptr;
    if (!eye) return;
    const float* right = eye;    // the rotation's rvec
    const float* up = eye + 3;   // its uvec
    int bitmap = -1;
    if (rfg::field<int16_t>(material, ParticleMaterial_numTextures) > 0) {
        uint8_t* ref = et_target(material + ParticleMaterial_textures);
        if (ref && rfg::field<int16_t>(ref, ShaderTextureRef_stage) > -1) bitmap = rfg::field<int>(ref, ShaderTextureRef_handle);
    }
    uint32_t columns = 1, rows = 1;
    if (bitmap != -1) textures::strip_tiles(bitmap, &columns, &rows);
    const int frames = int(columns * rows);
    const bool local = (flags & kLocalSpaceEmission) != 0;
    const float* origin = &rfg::field<float>(instance, ParticlesInstance_emissionPosition);
    const float* axes = &rfg::field<float>(instance, ParticlesInstance_emissionRotation);  // rvec, uvec, fvec
    const float* tint = &rfg::field<float>(instance, ParticlesInstance_tint);
    const float share = rfg::field<float>(renderable, Particles_tintShare);
    const float opacity = rfg::field<float>(instance, ParticlesInstance_opacity);
    const float elapsed = rfg::field<float>(instance, ParticlesInstance_elapsed);
    const float rate = rfg::field<float>(instance, ParticlesInstance_animRate);
    const bool random_frames = rfg::field<bool>(renderable, Particles_animRandomFrames);
    float scale[3];
    for (int a = 0; a < 3; ++a) scale[a] = 1.0f + (tint[a] - 1.0f) * share;
    rfgrt_screen_quad quads[kScreenQuadsMost];
    uint32_t n = 0;
    for (int i = 0; i < count && n < uint32_t(kScreenQuadsMost); ++i) {
        uint8_t* p = first + size_t(i) * ParticleIterative_size;
        const float* c = &rfg::field<float>(p, ParticleIterative_color);
        const float alpha = c[3] * opacity;
        if (!(alpha >= 1e-05f)) continue;  // the vertex shader moves a particle this faint off the screen
        const float* q = &rfg::field<float>(p, Particle_position);
        float pos[3] = {q[0], q[1], q[2]};
        if (local)
            for (int a = 0; a < 3; ++a) pos[a] = axes[a] * q[0] + axes[3 + a] * q[1] + axes[6 + a] * q[2] + origin[a];
        const float turn = rfg::field<float>(p, Particle_rotation);
        const float s = std::sin(turn), co = std::cos(turn);
        const float half_width = 0.5f * rfg::field<float>(p, ParticleIterative_currentSize);
        const float half_length = 0.5f * rfg::field<float>(p, ParticleIterative_currentLength);
        rfgrt_screen_quad& e = quads[n];
        float check = alpha;
        for (int a = 0; a < 3; ++a) {
            e.center[a] = pos[a];
            e.axis_u[a] = (co * right[a] + s * up[a]) * half_width;
            e.axis_v[a] = (s * right[a] - co * up[a]) * half_length;
            e.color[a] = c[a] * scale[a];
            check += e.center[a] + e.axis_u[a] + e.axis_v[a] + e.color[a];
        }
        if (!std::isfinite(check)) continue;
        e.bitmap = bitmap;
        e.alpha = alpha;
        e.flags = (material_flags & kAdditive) ? 1u : 0u;
        e.pad = 0.0f;
        int frame = 0;
        if (frames > 1) {
            float age = (elapsed - rfg::field<float>(p, Particle_timeCreated)) / (rfg::field<float>(p, Particle_lifetime) + 1e-06f);
            age = age < 0.0f ? 0.0f : (age > 1.0f ? 1.0f : age);
            const float random = random_frames ? (&rfg::field<float>(p, Particle_random))[3] : 0.0f;  // its random.w
            const float at = (rate * age + random) * float(frames);
            frame = (at > -2e9f && at < 2e9f) ? int(at) % frames : 0;  // (NaN: the first)
            if (frame < 0) frame += frames;
        }
        const float column = float(frame % int(columns)), row = float(frame / int(columns));
        e.uv[0] = column / float(columns);
        e.uv[1] = row / float(rows);
        e.uv[2] = (column + 1.0f) / float(columns);
        e.uv[3] = (row + 1.0f) / float(rows);
        ++n;
    }
    if (!n) return;
    screen_quads::add(quads, n);
    g_screen_emitters.fetch_add(1, std::memory_order_relaxed);
    g_screen_quads.fetch_add(n, std::memory_order_relaxed);
    if (bitmap != -1) g_screen_pictures.fetch_add(n, std::memory_order_relaxed);
    if (!g_screen_told.exchange(true)) {
        const rfgrt_screen_quad& e = quads[0];
        const float w = 2.0f * std::sqrt(e.axis_u[0] * e.axis_u[0] + e.axis_u[1] * e.axis_u[1] + e.axis_u[2] * e.axis_u[2]);
        const float h = 2.0f * std::sqrt(e.axis_v[0] * e.axis_v[0] + e.axis_v[1] * e.axis_v[1] + e.axis_v[2] * e.axis_v[2]);
        LOG("screens: the first screen's sprites handed over: %u of %d, bitmap %d (%u x %u frames), the first at (%.1f %.1f "
            "%.1f), %.2f x %.2f m, colour (%.2f %.2f %.2f) x alpha %.2f%s", n, count, bitmap, columns, rows, e.center[0],
            e.center[1], e.center[2], w, h, e.color[0], e.color[1], e.color[2], e.alpha, e.flags ? ", added" : "");
    }
}

// The screens' sprites to the path tracer (GI.ScreenLight with a GI that traces: screen_quads), from the particle
// renderer's hook, the screens known by Particles.NoLightEffects' names. Where they cannot be handed over, the screens
// are taken by their textures' names instead (GI.Screens, mirror/textures.cpp: screen_quads off).
bool install_screens(const Config& cfg, bool renderer_names) {
    if (!screen_quads::enabled()) return false;  // GI.ScreenLight 0, or a GI that does not trace: GI.Screens' way
    using namespace rfg::off;
    const char* why = nullptr;
    if (g_left_out.empty())
        why = "no effects named as screens (Particles.NoLightEffects)";
    else if (!renderer_names || !all_set({Particles_type, Particles_animRandomFrames, ParticleIterative_currentLength,
                                          Particle_rotation, Particle_timeCreated, Particle_random, Particle_lifetime,
                                          ParticlesInstance_alternateView, ParticlesInstance_hasAlternateView,
                                          ParticlesInstance_elapsed, ParticlesInstance_animRate, ParticleMaterial_numTextures,
                                          ParticleMaterial_textures, ShaderTextureRef_handle, ShaderTextureRef_stage,
                                          Entity_worldMatrix}))
        why = "this build lacks the names of the screens' particles";
    if (why) {
        screen_quads::set_enabled(false);
        LOG("screens: %s: the screens are taken by their textures' names instead (GI.Screens)", why);
        return false;
    }
    g_et_target = reinterpret_cast<EtTargetFn>(GetProcAddress(GetModuleHandleW(nullptr), "openrfg_et_ptr_target"));
    LOG("screens: while path tracing, the sprites of the effects named %s light the rays and the fog as the pictures they "
        "show (GI.ScreenLight %.2f), as VOM's renderer gives them; no particle light of theirs",
        cfg.particles_no_light_effects.c_str(), cfg.gi_screen_light);
    return true;
}

// The screens are lost (a hook could not be placed): their textures' names instead (GI.Screens).
void screens_lost(const char* why) {
    if (!g_screens) return;
    g_screens = false;
    screen_quads::set_enabled(false);
    LOG("screens: %s: the screens are taken by their textures' names instead (GI.Screens)", why);
}

}  // namespace

bool install(const Config& cfg) {
    g_particles = g_coronas = g_own_lights_off = g_screens = false;
    g_left_out.clear();
    const double b = cfg.particles_light_brightness;
    g_brightness = float(b > 0.0 ? (b < 100.0 ? b : 100.0) : 0.0);
    if (hooks::bound()) {
        LOG("particle lights: the game's renderer gives the path tracer its particles', coronas' and screens' light itself "
            "(VOM): none of the plugin's");
        return false;
    }
    using namespace rfg::off;
    const bool renderer_names =
        rfg::rva::rl_particle_renderer__render &&
        all_set({ParticlesInstance_renderable, Particles_material, ParticleMaterial_flags, Particles_flags,
                 Particles_colorCorrection, Particles_tintShare, ParticlesInstance_tint, ParticlesInstance_constants,
                 ParticlesInstance_iterative, ParticlesInstance_parametric, ParticlesInstance_emissionPosition,
                 ParticlesInstance_emissionRotation, ParticlesInstance_opacity, ParticleList_data, ParticleList_count,
                 ParticleIterative_size, ParticleParametric_size, ParticleIterative_color, ParticleIterative_currentSize,
                 ParticleIterative_additiveKey, ParticleConstants_colorMid, ParticleConstants_sizeMid,
                 ParticleConstants_additiveKeyMid, ParticleConstants_localSpace});
    // The screens' effects (Particles.NoLightEffects): no particle light of theirs; their pictures light as screens.
    // (sky_particles' hook on the effect templates tags their materials: template_made)
    const std::string& list = cfg.particles_no_light_effects;
    for (size_t at = 0; at <= list.size();) {
        size_t end = list.find(',', at);
        if (end == std::string::npos) end = list.size();
        std::string part = list.substr(at, end - at);
        while (!part.empty() && isspace(uint8_t(part.front()))) part.erase(part.begin());
        while (!part.empty() && isspace(uint8_t(part.back()))) part.pop_back();
        for (char& ch : part) ch = char(tolower(uint8_t(ch)));
        if (!part.empty()) g_left_out.push_back(part);
        at = end + 1;
    }
    if (!g_left_out.empty() && !(rfg::rva::vfx_effect_template__init &&
                                 all_set({VfxTemplate_data, VfxData_effectName, VfxData_numEmitters, VfxData_emitters,
                                          VfxEmitter_size, VfxEmitter_material}))) {
        LOG("particle lights: this build lacks the effect templates' names: Particles.NoLightEffects' effects are not known");
        g_left_out.clear();
    }
    g_screens = install_screens(cfg, renderer_names);
    if (!cfg.particles_lights || g_brightness <= 0.0f) {
        LOG("particle lights: off (Particles.Lights %d, Particles.LightBrightness %g)", int(cfg.particles_lights), b);
    } else if (!emitters::enabled()) {
        LOG("particle lights: none: the glowing things do not light the rays (GI.Emitters, GI.EmitterLight, GI.Enabled, "
            "Host.Enabled)");
    } else {
        g_particles = renderer_names;
        if (!g_particles) LOG("particle lights: this build lacks the particles' names: no light from them");
        g_coronas = rfg::rva::rl_particle_renderer__render_corona_internal &&
                    all_set({Corona_position, Corona_colorStart, Corona_radiusStart, Corona_intensityScale,
                             Corona_infiniteDepth, Corona_texture, Corona_opacity});
        if (!g_coronas) LOG("particle lights: this build lacks the coronas' names: no light from them");
        if (g_coronas && !hooks::create_this(rfg::rva::rl_particle_renderer__render_corona_internal, &d_corona, &o_corona,
                                             "rl_particle_renderer::render_corona_internal")) {
            LOG("particle lights: the coronas' hook failed: no light from them");
            g_coronas = false;
        }
        // (the particles' light needs sky_particles' hook, placed after this: particles_lost tells when it could not be)
        if (g_particles || g_coronas) {
            if (rfg::rva::vfx_effect__update_dynamic_lights && rfg::rva::rl_light__set_is_visible &&
                all_set({VfxEffect_template, VfxEffect_lights, Light_next, VfxTemplate_data, VfxData_numCoronas,
                         VfxData_numEmitters, VfxData_emitters, VfxEmitter_size, VfxEmitter_material, VfxEmitter_isIterative,
                         VfxEmitter_alwaysOnTop, VfxEmitter_useAdditiveKey, VfxEmitter_additiveKeyStart,
                         VfxEmitter_additiveKeyMidA, VfxEmitter_additiveKeyMidB, VfxEmitter_additiveKeyEnd}) &&
                hooks::create_this(rfg::rva::vfx_effect__update_dynamic_lights, &d_update_lights, &o_update_lights,
                                   "vfx_effect::update_dynamic_lights"))
                g_own_lights_off = true;
            else
                LOG("particle lights: the effects' lights' hook could not be placed: an effect the particles light keeps "
                    "its own lights too");
            LOG("particle lights: while path tracing, %s light the rays and the fog (Particles.LightBrightness %.2f)%s%s%s",
                g_particles && g_coronas ? "the glowing particles and the coronas"
                : g_particles            ? "the glowing particles"
                                         : "the coronas",
                g_brightness, g_own_lights_off ? "; an effect they light keeps its own lights off" : "",
                g_left_out.empty() ? "" : "; none from the effects named ",
                g_left_out.empty() ? "" : cfg.particles_no_light_effects.c_str());
        }
    }
    if (!g_particles && !g_coronas && !g_screens) return false;
    session::add_flush_handler(&report);
    return true;
}

bool wants_particles() { return g_particles || g_screens; }

void particles_lost() {
    screens_lost("no particle renderer's hook");
    if (!g_particles) return;
    g_particles = false;
    LOG("particle lights: no particle renderer's hook: no light from the particles");
}

bool wants_templates() { return (g_particles || g_screens) && !g_left_out.empty(); }

void templates_lost() {
    if (!wants_templates()) return;
    g_left_out.clear();
    screens_lost("no effect templates' hook: the screens' effects are not known");
    if (g_particles) LOG("particle lights: no effect templates' hook: Particles.NoLightEffects' effects light too");
}

void template_made(void* data) {
    if (!data || !wants_templates()) return;
    const char* name = rfg::field<const char*>(data, rfg::off::VfxData_effectName);
    if (!name || !left_out(name)) return;
    const int count = rfg::field<int>(data, rfg::off::VfxData_numEmitters);
    auto* emitters = rfg::field<uint8_t*>(data, rfg::off::VfxData_emitters);
    if (!emitters || count <= 0 || count > 1024) return;
    for (int i = 0; i < count; ++i) {
        uint8_t* material = emitters + size_t(i) * rfg::off::VfxEmitter_size + rfg::off::VfxEmitter_material;
        rfg::field<int>(material, rfg::off::ParticleMaterial_flags) |= kLeftOut;
    }
    if (g_effects_left_out.fetch_add(1) < 16)
        LOG("particles: %s, its %d emitters %s (Particles.NoLightEffects)", name, count,
            g_screens ? "light as a screen's pictures, not as particles" : "give no light");
}

void particles(void* camera, void* instance) {
    if ((!g_particles && !g_screens) || !instance || !active::on()) return;
    using namespace rfg::off;
    auto* renderable = rfg::field<uint8_t*>(instance, ParticlesInstance_renderable);
    auto* material = renderable ? rfg::field<uint8_t*>(renderable, Particles_material) : nullptr;
    // (the game draws nothing of an emitter without a colour correction)
    if (!material || !rfg::field<void*>(renderable, Particles_colorCorrection)) return;
    const int material_flags = rfg::field<int>(material, ParticleMaterial_flags);
    if (material_flags & kLeftOut) {  // a screen's: the light of its pictures, not a particle light
        if (g_screens)
            screen(camera, instance, renderable, material, material_flags);
        return;
    }
    if (!g_particles || !emitters::enabled() || (material_flags & kNoLight)) return;
    const bool additive = (material_flags & kAdditive) != 0;
    const uint32_t flags = rfg::field<uint32_t>(renderable, Particles_flags);
    const bool iterative = (flags & kIterative) != 0;
    auto* list = static_cast<uint8_t*>(instance) + (iterative ? ParticlesInstance_iterative : ParticlesInstance_parametric);
    auto* first = rfg::field<uint8_t*>(list, ParticleList_data);
    const int n = std::min(rfg::field<int>(list, ParticleList_count), kDrawnMost);
    auto* constants = rfg::field<uint8_t*>(instance, ParticlesInstance_constants);
    if (!iterative && !constants) return;  // (the game draws no parametric particles without their constants)
    const float off[3] = {0.0f, 0.0f, 0.0f};  // (a light switched off: its place and colour nothing)
    if (n <= 0 || !first) {  // drawn with none left: its light goes out now
        emitters::push(off, off, 0.1f, kReachMin, instance, -1);
        return;
    }
    const bool local = (flags & kLocalSpaceEmission) != 0 || (!iterative && rfg::field<float>(constants, ParticleConstants_localSpace) > 0.0f);
    const float* origin = &rfg::field<float>(instance, ParticlesInstance_emissionPosition);
    const float* axes = &rfg::field<float>(instance, ParticlesInstance_emissionRotation);  // rvec, uvec, fvec
    const uint32_t stride = iterative ? ParticleIterative_size : ParticleParametric_size;
    const float* mid_color = !iterative ? &rfg::field<float>(constants, ParticleConstants_colorMid) : nullptr;
    const float mid_size = !iterative ? rfg::field<float>(constants, ParticleConstants_sizeMid) : 0.0f;
    const float mid_key = !iterative ? rfg::field<float>(constants, ParticleConstants_additiveKeyMid) : 0.0f;
    const int step = (n + kSamples - 1) / kSamples;
    // sums: light, its weight (luminance), the weighted places (from the first one read: no large numbers squared) and
    // squared distances, the sprites' weighted squared half-size
    double sum[3] = {0.0, 0.0, 0.0}, weight = 0.0, at[3] = {0.0, 0.0, 0.0}, at2 = 0.0, own2 = 0.0;
    double ref[3] = {0.0, 0.0, 0.0};
    int read = 0;
    for (int i = 0; i < n; i += step, ++read) {
        uint8_t* p = first + size_t(i) * stride;
        const float* c = iterative ? &rfg::field<float>(p, ParticleIterative_color) : mid_color;
        const float size = std::clamp(iterative ? rfg::field<float>(p, ParticleIterative_currentSize) : mid_size, 0.0f, 8.0f);
        const float k = added(additive, iterative ? rfg::field<float>(p, ParticleIterative_additiveKey) : mid_key) *
                        clamp01(c[3]) * size * size;
        const float rgb[3] = {c[0] * c[0] * k, c[1] * c[1] * k, c[2] * c[2] * k};
        const float w = luminance(rgb);
        if (!(w > 0.0f) || !(w < 1e6f)) continue;
        const float* q = &rfg::field<float>(p, Particle_position);
        double pos[3] = {q[0], q[1], q[2]};
        if (local)
            for (int a = 0; a < 3; ++a) pos[a] = double(axes[a]) * q[0] + double(axes[3 + a]) * q[1] + double(axes[6 + a]) * q[2] + origin[a];
        if (!(weight > 0.0))
            for (int a = 0; a < 3; ++a) ref[a] = pos[a];
        double d2 = 0.0;
        for (int a = 0; a < 3; ++a) {
            const double d = pos[a] - ref[a];
            sum[a] += rgb[a];
            at[a] += w * d;
            d2 += d * d;
        }
        at2 += w * d2;
        own2 += w * 0.25 * double(size) * double(size);
        weight += w;
    }
    g_emitters.fetch_add(1, std::memory_order_relaxed);
    g_read.fetch_add(uint64_t(read), std::memory_order_relaxed);
    if (!(weight > 0.0)) {  // none of them glows now (a key gone down): out now
        emitters::push(off, off, 0.1f, kReachMin, instance, -1);
        return;
    }
    float position[3];
    double spread2 = at2 / weight;
    for (int a = 0; a < 3; ++a) {
        const double m = at[a] / weight;
        position[a] = float(ref[a] + m);
        spread2 -= m * m;
    }
    // as big as the ball they fill (evenly spread in a ball of radius R, their spread^2 is 3/5 R^2), with the sprites' size
    const float radius = std::clamp(float(std::sqrt(std::max(spread2, 0.0) * (5.0 / 3.0) + own2 / weight)), 0.1f, 4.0f);
    // the effect's opacity, its tint by the emitter's share of it (the shader's), the particles not read
    const float* tint = &rfg::field<float>(instance, ParticlesInstance_tint);
    const float share = clamp01(rfg::field<float>(renderable, Particles_tintShare));
    const float scale = clamp01(rfg::field<float>(instance, ParticlesInstance_opacity)) * kParticleLight * g_brightness *
                        float(n) / float(read);
    float color[3];
    for (int a = 0; a < 3; ++a) color[a] = float(sum[a]) * scale * (1.0f + (std::max(tint[a], 0.0f) - 1.0f) * share);
    if (!std::isfinite(position[0] + position[1] + position[2] + luminance(color))) return;
    emitters::push(position, color, radius, reach(color), instance, -1);
    g_out.fetch_add(1, std::memory_order_relaxed);
    if (!g_told.exchange(true))
        LOG("particle lights: the first emitter lit: %d particles (%d read), at (%.1f %.1f %.1f), light (%.2f %.2f %.2f), "
            "radius %.2f m, reach %.1f m", n, read, position[0], position[1], position[2], color[0], color[1], color[2],
            radius, reach(color));
}

void report(bool) {
    if (g_particles || g_coronas)
        LOG("particle lights: %llu emitters drawn glowing (%llu particles read), %llu lit; %llu coronas; the own lights of "
            "effects kept off %llu times; %u effects left out (Particles.NoLightEffects)",
            (unsigned long long)g_emitters.load(), (unsigned long long)g_read.load(), (unsigned long long)g_out.load(),
            (unsigned long long)g_corona_count.load(), (unsigned long long)g_effects_off.load(), g_effects_left_out.load());
    if (g_screens)
        LOG("screens: %llu emitters of %u screens' effects drawn, %llu sprites handed over as pictures (%llu of them with "
            "their bitmap)",
            (unsigned long long)g_screen_emitters.load(), g_effects_left_out.load(),
            (unsigned long long)g_screen_quads.load(), (unsigned long long)g_screen_pictures.load());
}

}  // namespace particle_lights
