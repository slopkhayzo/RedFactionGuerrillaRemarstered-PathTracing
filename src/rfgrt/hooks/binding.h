#pragma once
// A game with seams for the plugin's hooks passes this to rfgrt_set_binding (main.cpp) before InitializeASI: OpenRFG64
// VOM, which builds the plugin as its renderer backend and has a line at the top of each hooked function where a
// handler can be attached. Every hook is then offered to the game first, by the function's name in the game's PDB, and
// only a hook it declines becomes a MinHook detour. Plain C at global scope: the game includes it next to code of its
// own with the plugin's namespace names (hooks, rfg).
struct rfgrt_binding {
    // Attaches `detour` to the game's seam of the function `name`, with `params` its parameters as the names table
    // writes them (game/rfg_symbols_names.generated.h), or null for a D3D11 interface's method by
    // "Interface::Method" (hooks::create_now). `original` receives what the detour calls on, as MinHook's trampoline
    // would. `now`: on at once (create_now); otherwise at enable_all. False: the game has no seam there.
    bool (*attach)(const char* name, const char* params, void* detour, void** original, bool now);
    // Turns on what attach put on the seams without `now` (hooks::enable_all).
    void (*enable_all)();
    // The game's call site of the call a seam passed to the running handler; `return_address` outside of one
    // (hooks::caller).
    const void* (*caller)(const void* return_address);
};

// A particle that gives light, as the game's particle renderer hands it to rfgrt_screen_quads (main.cpp) while it
// draws it: a quad in world space, its corner at u, v (0..1 across the bitmap's rectangle) at center + (2u - 1) axis_u +
// (2v - 1) axis_v, and what the game multiplies its bitmap by (rfgrt_frame::ScreenQuad, with the game's bitmap handle).
// OpenRFG (VOM): a point or spot light the game would draw in a light pass, as its render_lighting_passes hands it to
// rfgrt_scene_lights (main.cpp) when the path tracer lights the frame with them itself (Lights.PathTraced): its light
// pass then is not drawn. World space; the colour the pass would use (its distance fade in it); the light pass's
// attenuation, full within range_start, linear to nothing at range; a spot's cone as its hot spot gives it (full
// within cos_hotspot, nothing past cos_falloff).
struct rfgrt_scene_light {
    float position[3];
    float range;
    float color[3];
    float range_start;
    float direction[3];  // a spot's (unit); 0 for a point light
    float cos_hotspot;
    float cos_falloff;
    float source_radius; // its source's size, for soft shadows
    float fixture;       // within this of it nothing shadows it (its lamp's own mesh)
    unsigned int type;   // 1 point, 2 spot
};

struct rfgrt_screen_quad {
    float center[3];
    int bitmap;      // the game's bitmap handle (bm_get_entry's), -1 none
    float axis_u[3];
    float alpha;     // the particle's alpha, the effect's opacity in it
    float axis_v[3];
    unsigned int flags;  // bit 0: drawn additive
    float color[3];  // the particle's colour, the effect's tint in it
    float pad;
    float uv[4];     // the bitmap's rectangle (its animation frame's): u0, v0, u1, v1
};
