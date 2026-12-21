#pragma once
// Particles.Lights: in a game whose renderer gives the path tracer no light of its particles (rfg.exe and OpenRFG64; VOM's
// renderer pushes its own, rl_particle_renderer.cpp), the plugin makes them from where the game draws them: each glowing
// emitter and each corona lights the rays and the fog, with shadows, through the emitters' list (render/emitters.h).
//
// An emitter, as rl_particle_renderer::render draws it (the hook render/sky_particles.cpp places): the particles the game
// draws (at most 499 a frame), at most kSamples of them read, spread over all of them. A particle's light is its colour
// (gamma-encoded: squared) x its alpha x its size^2 x how much of it is added light: all of it with an additive material;
// with another, its additive key's share (the game blends it from alpha-blended at 0 to added at 1), none up to 0.3
// (smoke and dust), all from 0.7, smoothly between, so a key that changes along a particle's life fades its light. An
// iterative particle has its own colour, size and key; a parametric one is animated by the shader, the instance's
// mid-life keys stand for all of them. One light for the emitter: at the light-weighted middle of its particles (in the
// emitter's local space moved into the world when it emits there), as big as the ball they fill (their spread, the
// sprites' own size), its colour their sum x the effect's opacity and its tint as the game applies it (by the emitter's
// share of it), reaching as far as it is bright. No light from subtractive, distortion and always-on-top particles, none
// from those drawn with the sky (Particles.WithSkyEffects), and none from Particles.NoLightEffects' effects: the screens
// (kiosks, computers), layers of large sprites whose picture is in their bitmaps, whose light this would take for a big
// white lamp; their templates' materials are tagged as they are made (template_made, from sky_particles' hook on the
// effect templates). An emitter drawn with no particle left is switched off at once (its light is not held).
// The screens give their light as the pictures they show instead (GI.ScreenLight, with a GI that traces): each of their
// sprites goes to the path tracer as a quad of its picture, as VOM's particle renderer hands them (mirror/screen_quads.h,
// rl_particle_renderer.cpp's rl_rt_screens_capture), from the same hook; without them (GI.ScreenLight 0, or a hook or
// name missing) the screens are taken by their textures' names (GI.Screens), as before VOM's renderer gave them.
// A corona (rl_particle_renderer::render_corona_internal, its first phase: the one that draws it): at its place, its
// start colour (squared) x its alpha x its intensity x its opacity, about a tenth of its glow's size, its texture's hue;
// not the infinite-depth ones (the sun's glare and lens flares).
// An effect lit that way (a corona, or an emitter whose particles are mostly added light) keeps its own lights off
// (vfx_effect::update_dynamic_lights): an explosion or a fire was lit twice, the second time by its template's light.
#include <cstdint>

struct Config;

namespace particle_lights {

// After emitters::install and the GI's settings (screen_quads::set_enabled): the coronas' and the effects' lights'
// hooks. The particles' and the screens' own come from sky_particles' hook on the particle renderer (wants_particles);
// false when there is nothing to light.
bool install(const Config& cfg);
// Whether the particle renderer's hook should be placed for the particles' or the screens' light.
bool wants_particles();
// sky_particles could not place the particle renderer's hook: no particle lights (the coronas' stay), the screens by
// their textures' names.
void particles_lost();
// Whether the effect templates' hook should be placed for Particles.NoLightEffects; templates_lost: it could not be.
bool wants_templates();
void templates_lost();
// The effect templates' hook, after vfx_effect_template::init made one (its vfx_data): a Particles.NoLightEffects
// effect's particle materials tagged, so that they give no particle light (a screen's: its pictures').
void template_made(void* data);
// The particle renderer's hook, before the game draws an emitter (rl_renderable_particles_instance) outside its
// distortion pass, with the camera it is drawn for: its light, or a screen's pictures.
void particles(void* camera, void* instance);
void report(bool at_exit);

}  // namespace particle_lights
