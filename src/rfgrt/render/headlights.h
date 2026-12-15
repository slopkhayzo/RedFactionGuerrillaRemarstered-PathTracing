#pragma once
#include <cstdint>

struct Config;
struct rfgrt_scene_light;

// Lights.Headlights: the cars' headlights as spot lights for the path tracer, in a game whose cars have none (rfg.exe and
// OpenRFG64 draw their headlights as coronas only; OpenRFG's Dynamic Lights gives each of VOM's cars one,
// vehicle_effects.cpp). Made as VOM makes them: where the game updates a car's lights each frame
// (vehicle_effects_process_lights, after the car's physics step, on the sim thread), a car shown with its engine running
// and its headlights on gets one spot light, at the middle of its unbroken, attached headlights (their tags), 30 cm ahead,
// along their mean direction, with VOM's reach, cone and colour. The nearest Lights.Headlights cars' spots go to the path
// tracer with the game's own lights (render/lights.cpp's hand-over, Lights.PathTraced), faded out with distance as VOM's
// Dynamic Lights fades its lights at its default level. Only where the plugin hands the game's lights over (not in VOM).
namespace headlights {

// The most spots handed over in a frame (the traced lights' slot holds 32 lights in all).
constexpr uint32_t kMaxSpots = 32;

// From lights::install, when the lighting passes' hook hands the game's lights over: the hook on the game's per-car light
// update. False when it could not be placed (no headlights then).
bool install(const Config& cfg);
bool enabled();
// The render thread, in the lighting passes' hand-over: the spots of the nearest cars to `camera` (world space), at most
// `max` of them, into `out` (world space, their distance fade in their colour). Returns how many.
uint32_t collect(const float camera[3], rfgrt_scene_light* out, uint32_t max);

}  // namespace headlights
