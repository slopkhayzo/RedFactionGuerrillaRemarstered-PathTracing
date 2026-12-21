#pragma once
// OpenRFG (VOM): the game's point and spot lights for the path tracer to light the frame with itself (Lights.PathTraced):
// the GI and the volumetric fog sample them with the emitters (rtcore emitters.hlsli), soft-shadowed by their rays, and
// VOM's render_lighting_passes draws no light pass for them (it hands them over through rfgrt_scene_lights, main.cpp,
// as it would have drawn them: their distance fade in their colour). In a game that does not (rfg.exe, OpenRFG64), the
// plugin's hook on render_lighting_passes does the same (render/lights.cpp). The explosions, the lamps placed in the
// levels and the headlights (OpenRFG's Dynamic Lights gives each of VOM's cars a spot light; rfg.exe and OpenRFG64 draw
// theirs as coronas only, so there the plugin makes the spots itself, render/headlights.h): they light the fog too, the
// headlights' beams in it.
#include <cstdint>

struct rfgrt_scene_light;
namespace rfgrt_frame {
struct SlotHeader;
}

namespace traced_lights {

void set_enabled(bool on);
bool enabled();
// From VOM's renderer (or the plugin's lighting passes' hook), while it renders a frame: that frame's lights (a list replaces the frame's; an empty one leaves it).
void add(const rfgrt_scene_light* lights, uint32_t count);
// The render thread, at a frame's start: the lights handed over during the frame before become the frame's.
void collect();
// The frame scene's worker: the frame's lights into its slot (render-offset space).
void write(rfgrt_frame::SlotHeader* h);
void log_stats();

}  // namespace traced_lights
