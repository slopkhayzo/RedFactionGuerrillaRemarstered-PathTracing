// rfgrt: path tracing for Red Faction Guerrilla Re-Mars-tered, loaded by Ultimate ASI Loader. Today's rfg.exe is
// 32-bit and the ray tracing core runs in rfgrt_host.exe (64-bit); built for x64, the plugin runs the core in-process
// for a 64-bit rfg.exe. See research/docs.
#include <windows.h>

#include <cmath>
#include <mutex>
#include <string>
#include <vector>

#include "core/active.h"
#include "core/build_check.h"
#include "core/config.h"
#include "core/gameloop.h"
#include "core/log.h"
#include "core/session.h"
#include "dev/fly_camera.h"
#include "dev/screenshot_key.h"
#include "game/openrfg64.h"
#include "game/rfg.h"
#include "harness/shader_dump.h"
#include "hooks/binding.h"
#include "hooks/hooks.h"
#include "menu/display_rows.h"
#include "mirror/screen_quads.h"
#include "mirror/traced_lights.h"
#include "mirror/geometry.h"
#include "mirror/instances.h"
#include "mirror/textures.h"
#include "present/presenter.h"
#include "render/gi.h"
#include "render/lights.h"
#include "render/seam.h"
#include "render/emitters.h"
#include "render/particle_lights.h"
#include "render/sky_particles.h"
#include "rt/link.h"
#include "test/automation.h"

// (defined below; the display menu's rows call them as a game with rows of its own does)
extern "C" __declspec(dllexport) void rfgrt_set_dlss_mode(int mode);
extern "C" __declspec(dllexport) void rfgrt_set_frame_generation(int on);

namespace {

HMODULE g_module = nullptr;
// rfgrt_state(): 0 not started, 1 inactive (the log says why), 2 running.
volatile LONG g_state = 0;
// DLSS's mode as the game sets it (rfgrt_set_dlss_mode), in place of rfgrt.ini's DLSS.Mode; -1: rfgrt.ini's.
volatile LONG g_dlss_mode = -1;
// Frame generation as the game sets it (rfgrt_set_frame_generation), in place of FrameGeneration.Enabled; -1: rfgrt.ini's.
volatile LONG g_frame_generation = -1;

int clamp_dlss_mode(int mode) { return mode < 0 ? 0 : mode > 5 ? 5 : mode; }

std::wstring module_dir() {
    wchar_t path[MAX_PATH];
    DWORD n = GetModuleFileNameW(g_module, path, MAX_PATH);
    std::wstring s(path, n);
    return s.substr(0, s.find_last_of(L"\\/"));
}

void init() {
    InterlockedExchange(&g_state, 1);  // until the end
    const std::wstring dir = module_dir();
    Config cfg = load_config(dir + L"\\rfgrt.ini");
    session::init(cfg, dir);
    LOG("rfgrt %s (%s) starting (plugin folder %ls)", RFGRT_VERSION, sizeof(void*) == 8 ? "64-bit" : "32-bit", dir.c_str());
    LOG("config: %s", describe(cfg).c_str());
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    LOG("exe %ls loaded at %p", exe, reinterpret_cast<void*>(rfg::base()));

    std::string detail;
    const int build = identify_build(detail);
    LOG("build check: %s", detail.c_str());
    if (build < 0) {
        LOG("unknown rfg.exe build: plugin stays inactive");
        return;
    }
    if (build == rfg::openrfg64::build_index()) {
        // OpenRFG64-memtest: the values come from the program's own PDB, by name, or from the names table a game that
        // builds the plugin wrote beside it from that PDB (game/openrfg64.cpp).
        std::string report;
        const int missing = rfg::openrfg64::load(dir, report);
        size_t start = 0;
        for (size_t end = report.find('\n'); end != std::string::npos; start = end + 1, end = report.find('\n', start))
            LOG("%s", report.substr(start, end - start).c_str());
        if (missing > 0) LOG("OpenRFG64: %d names missing: the hooks on them stay off", missing);
    }
    rfg::select_build(build);  // before anything uses a game address or offset
    if (!cfg.enabled) {
        LOG("disabled in config");
        return;
    }
    // The display menu's rows (menu/display_rows.h), in a game without rows of its own: OpenRFG64 VOM binds its seams
    // and sets the renderer, DLSS and frame generation itself, before InitializeASI.
    const bool rows = cfg.menu_rows && !hooks::bound() && !active::switchable() && InterlockedCompareExchange(&g_dlss_mode, 0, 0) < 0 &&
                      InterlockedCompareExchange(&g_frame_generation, 0, 0) < 0;
    if (!hooks::init()) return;
    if (!gameloop::install()) {
        LOG("main-loop hook failed: plugin stays inactive");
        return;
    }
    gameloop::add_end(&session::on_frame);
    automation::install(cfg);
    // The ray tracing core: started by the first mesh (scene mirror) or the first frame (seam) that needs it.
    rtlink::Options link;
    link.mode = cfg.host_mode;
    link.host_exe = cfg.host_path.empty() ? dir + L"\\rfgrt\\rfgrt_host.exe" : cfg.host_path;
    link.log_path = session::run_dir() + L"\\rfgrt_host.log";
    link.ring_mb = uint32_t(cfg.ring_mb > 0 ? cfg.ring_mb : 32);
    link.snapshots = cfg.host_enabled && cfg.mirror_enabled;
    link.max_instances = uint32_t(cfg.max_instances > 0 ? cfg.max_instances : 65536);
    link.max_skins = cfg.skinning ? 512 : 0;
    link.max_bones = cfg.skinning ? 16384 : 0;  // (a frame poses a few hundred; each slot holds them: the 32-bit game's address space)
    link.shadow_rays = cfg.shadow_rays;
    link.shadow_sun_angle = float(cfg.shadow_sun_angle);
    link.shadow_filter_radius = cfg.shadow_filter_radius;
    link.shadow_history = cfg.shadow_history;
    link.shadow_terminator_skip = float(cfg.shadow_terminator_skip < 0.0 ? 0.0 : cfg.shadow_terminator_skip > 2.0 ? 2.0 : cfg.shadow_terminator_skip);
    // The path-traced irradiance holds the occlusion already: no ambient occlusion rays on top of it (R stays 1), unless
    // AO.WithGI asks for them.
    const bool gi_traced = cfg.gi_enabled && cfg.gi_debug == 0 && cfg.host_mode == rfgrt_ipc::kModeSunShadows;
    link.ao_rays = cfg.ao_enabled && cfg.host_mode == rfgrt_ipc::kModeSunShadows && (!gi_traced || cfg.ao_with_gi)
                       ? (cfg.ao_rays > 0 ? cfg.ao_rays : 1)
                       : 0;
    link.ao_radius = float(cfg.ao_radius > 0.05 ? cfg.ao_radius : 0.05);
    link.debug_view = cfg.debug_view;
    link.gi_rays = gi_traced ? (cfg.gi_rays > 0 ? cfg.gi_rays : 1) : 0;
    link.gi_length = float(cfg.gi_length > 1.0 ? cfg.gi_length : 1.0);
    link.gi_albedo = float(cfg.gi_albedo);
    link.gi_history = cfg.gi_history > 1 ? cfg.gi_history : 1;
    link.gi_filter_radius = cfg.gi_filter_radius >= 0 ? cfg.gi_filter_radius : 0;
    link.gi_bounce = float(cfg.gi_bounce >= 0.0 ? cfg.gi_bounce : 0.0);
    link.gi_sun_bounce_albedo =
        float(cfg.gi_sun_bounce_albedo < 0.0 ? 0.0 : cfg.gi_sun_bounce_albedo > 1.0 ? 1.0 : cfg.gi_sun_bounce_albedo);
    // The shaded surfaces' light feeds back through the next frames' bounces: at most 0.5, so each round passes on at
    // most half of the last.
    link.gi_shade_bounce_albedo =
        float(cfg.gi_shade_bounce_albedo < 0.0 ? 0.0 : cfg.gi_shade_bounce_albedo > 0.5 ? 0.5 : cfg.gi_shade_bounce_albedo);
    link.gi_sky = float(cfg.gi_sky >= 0.0 ? cfg.gi_sky : 0.0);
    // the particles that give light: taken only for a GI that traces (mirror/screen_quads.h)
    link.gi_screen_light = gi_traced ? float(cfg.gi_screen_light < 0.0 ? 0.0 : cfg.gi_screen_light > 64.0 ? 64.0 : cfg.gi_screen_light) : 0.0f;
    screen_quads::set_enabled(link.gi_screen_light > 0.0f);
    // OpenRFG (VOM): the game's lights path traced (with the GI, which samples them)
    traced_lights::set_enabled(cfg.lights_path_traced && cfg.gi_enabled && cfg.gi_debug == 0 && cfg.host_enabled &&
                               cfg.host_mode == rfgrt_ipc::kModeSunShadows);
    link.gi_cache = cfg.gi_cache;
    link.gi_glass = cfg.gi_glass;
    link.gi_denoiser = cfg.gi_denoiser < 0 ? 0 : cfg.gi_denoiser > 2 ? 2 : cfg.gi_denoiser;
    {
        const LONG game = InterlockedCompareExchange(&g_dlss_mode, 0, 0);
        link.dlss_mode = game >= 0 ? int(game) : clamp_dlss_mode(cfg.dlss_mode);
        if (link.gi_denoiser == 2) LOG("DLSS: mode %d (%s)", link.dlss_mode, game >= 0 ? "the game's setting" : "DLSS.Mode");
    }
    link.fog = cfg.fog_enabled && cfg.gi_enabled;
    link.fog_sun_share = float(cfg.fog_sun_share < 0.0 ? 0.0 : cfg.fog_sun_share > 1.0 ? 1.0 : cfg.fog_sun_share);
    link.fog_anisotropy = float(cfg.fog_anisotropy < -0.9 ? -0.9 : cfg.fog_anisotropy > 0.9 ? 0.9 : cfg.fog_anisotropy);
    link.fog_density = float(cfg.test_fog_density < 0.0 ? 0.0 : cfg.test_fog_density > 100.0 ? 100.0 : cfg.test_fog_density);
    link.fog_near = float(cfg.fog_near < 0.0 ? 0.0 : cfg.fog_near > 1.0 ? 1.0 : cfg.fog_near);
    link.fog_history = cfg.fog_history < 1 ? 1 : cfg.fog_history > 200 ? 200 : cfg.fog_history;
    link.fog_rays = cfg.fog_rays < 1 ? 1 : cfg.fog_rays > 4 ? 4 : cfg.fog_rays;
    link.fog_filter = cfg.fog_filter;
    link.fog_walls = cfg.fog_walls;
    link.fog_glass = cfg.fog_glass;
    link.fog_sky_haze = cfg.fog_sky_haze;
    link.fog_bounce = float(cfg.fog_bounce > 0.0 ? (cfg.fog_bounce < 10.0 ? cfg.fog_bounce : 10.0) : 0.0);  // OpenRFG (VOM)
    link.fog_lights_surfaces = float(cfg.fog_lights_surfaces > 0.0 ? (cfg.fog_lights_surfaces < 10.0 ? cfg.fog_lights_surfaces : 10.0) : 0.0);
    link.fog_lights_history = cfg.fog_lights_history < 0 ? 0 : cfg.fog_lights_history > 200 ? 200 : cfg.fog_lights_history;  // OpenRFG (VOM)
    link.fog_lights = float(cfg.fog_lights > 0.0 ? (cfg.fog_lights < 10.0 ? cfg.fog_lights : 10.0) : 0.0);  // OpenRFG (VOM)
    {  // OpenRFG64 Fog.IndoorDust: the share of the light taken over 10 m, as an extinction per metre
        const double share = cfg.fog_indoor_dust < 0.0 ? 0.0 : cfg.fog_indoor_dust > 0.9 ? 0.9 : cfg.fog_indoor_dust;
        link.fog_dust = float(-std::log(1.0 - share) / 10.0);
        link.fog_dust_light = float(cfg.fog_indoor_dust_light < 0.0 ? 0.0 : cfg.fog_indoor_dust_light > 10.0 ? 10.0 : cfg.fog_indoor_dust_light);
    }
    link.gi_sky_drawn = float(cfg.gi_sky_drawn < 0.0 ? 0.0 : cfg.gi_sky_drawn > 2.0 ? 2.0 : cfg.gi_sky_drawn);
    link.refl_enabled = cfg.refl_enabled && cfg.host_enabled && cfg.host_mode == rfgrt_ipc::kModeSunShadows;
    link.refl_length = float(cfg.refl_length > 1.0 ? cfg.refl_length : 1.0);
    link.refl_gloss = float(cfg.refl_gloss > 1.0 ? cfg.refl_gloss : 1.0);
    link.refl_history = cfg.refl_history > 1 ? cfg.refl_history : 1;
    link.refl_filter_radius = cfg.refl_filter_radius >= 0 ? cfg.refl_filter_radius : 0;
    link.refl_blur_distance = cfg.refl_blur_distance > 0.0 ? float(cfg.refl_blur_distance) : 0.0f;
    link.refl_glass = cfg.refl_glass && cfg.gi_glass;
    link.refl_glass_f0 = float(cfg.refl_glass_f0 < 0.0 ? 0.0 : cfg.refl_glass_f0 > 1.0 ? 1.0 : cfg.refl_glass_f0);
    link.frosted_glass = cfg.gi_frosted_glass;
    link.window_tint = cfg.gi_window_tint && cfg.host_mode == rfgrt_ipc::kModeSunShadows;
    // OpenRFG64 GI.GlassTint: with the glass's light (its pipeline sets the panes up) and the GI's view (gi::on_lit)
    link.glass_tint = cfg.gi_glass && cfg.gi_enabled && cfg.gi_debug == 0 && cfg.host_mode == rfgrt_ipc::kModeSunShadows
                          ? float(cfg.gi_glass_tint < 0.0 ? 0.0 : cfg.gi_glass_tint > 1.0 ? 1.0 : cfg.gi_glass_tint)
                          : 0.0f;
    link.tlas_fast_trace = cfg.tlas_fast_trace;
    link.dred = cfg.host_dred;
    link.gi_clamp = float(cfg.gi_clamp > 0.0 ? cfg.gi_clamp : 0.0);  // OpenRFG64 GI.Clamp
    if (cfg.gi_terrain_albedo.size() >= 3)
        for (int i = 0; i < 3; ++i)
            link.terrain_albedo[i] = float(cfg.gi_terrain_albedo[size_t(i)] < 0.0 ? 0.0 : cfg.gi_terrain_albedo[size_t(i)] > 1.0 ? 1.0
                                                                                                                         : cfg.gi_terrain_albedo[size_t(i)]);
    link.light_masks = cfg.lights_enabled && cfg.host_enabled && cfg.host_mode == rfgrt_ipc::kModeSunShadows
                           ? (cfg.lights_max < 1 ? 1 : cfg.lights_max > int(rfgrt_ipc::kMaxLightMasks) ? int(rfgrt_ipc::kMaxLightMasks) : cfg.lights_max)
                           : 0;
#if defined(RFGRT_LOCAL_CORE)
    link.in_process = true;
#endif
    rtlink::core_link().configure(link);
    // the materials' diffuse maps for the rays' hits: only where rays look at surfaces (GI, reflections), with the mirror
    textures::set_enabled(cfg.gi_textures && link.snapshots && (link.gi_rays > 0 || link.refl_enabled));
    textures::set_emission(cfg.gi_emissive, cfg.gi_glow, cfg.gi_self_lit, cfg.gi_effect_glow);
    textures::set_gloss(cfg.refl_gloss_scale);  // OpenRFG64: Reflections.GlossScale (per-material reflection sharpness)
    textures::set_screens(cfg.gi_screens);  // OpenRFG64: GI.Screens  // OpenRFG64: lamps, screens and glow halos light the rays' hits
    LOG("textures: the materials' diffuse maps %s", textures::enabled() ? "go to the core for the rays' hits (GI.Textures)"
                                                                        : "stay the game's (every hit a plain grey)");
    if (!lights::install(cfg)) LOG("lights hooks failed: no shadows for the dynamic lights");
    if (!gi::install(cfg)) LOG("gi hooks failed: no global illumination");
    emitters::install(cfg);         // OpenRFG64: glowing particles, coronas and meshes light the rays (logs its own)
    particle_lights::install(cfg);  // the plugins: their particles' and coronas' light (Particles.Lights; logs its own)
    sky_particles::install(cfg);    // logs its own outcome (its particle renderer's hook gives the particles' light too)
    if (!seam::install(cfg)) {
        LOG("frame seam hooks failed: plugin stays inactive");
        return;
    }
    session::add_flush_handler(&seam::shutdown);
    if (!geometry::install(cfg)) {
        LOG("geometry hooks failed: plugin stays inactive");
        return;
    }
    session::add_flush_handler(&geometry::report);
    if (!instances::install(cfg)) {
        LOG("instance hooks failed: plugin stays inactive");
        return;
    }
    session::add_flush_handler(&instances::report);
    if (!shader_dump::install(cfg)) LOG("shader dump hooks failed: no shaders saved");
    {
        const LONG game = InterlockedCompareExchange(&g_frame_generation, 0, 0);
        Config fg = cfg;
        if (game >= 0) fg.fg_enabled = game != 0;  // the game's setting (rfgrt_set_frame_generation) before its start
        if (!presenter::install(fg, rows)) LOG("presenter hooks failed: no frame generation");
    }
    if (rows) {
        // (64-bit: built with Streamline; 32-bit: rfgrt_present.exe next to rfgrt_host.exe)
        const bool kFrameGeneration = presenter::available();
        const display_rows::Actions actions{&rfgrt_set_dlss_mode, &rfgrt_set_frame_generation};
        display_rows::install(cfg, dir + L"\\rfgrt.ini", kFrameGeneration, actions);
    }
    // (once the plugin is sure to run, and after the automation's input script: its input reaches the fly camera)
    if (!fly_camera::install(cfg)) LOG("fly camera hooks failed: no fly camera");
    if (!screenshot_key::install(cfg)) LOG("screenshot hook failed: no screenshot key");
    if (!hooks::enable_all()) return;
    if (hooks::seamed() > 0) LOG("hooks: %d on the game's seams", hooks::seamed());
    if (active::switchable())
        LOG("path tracing switches with the game's renderer: %s now", active::on() ? "on" : "off (the game's own rendering)");
    session::start_watchdog();
    InterlockedExchange(&g_state, 2);
    LOG("initialization complete");
}

// A switch of path tracing (core/active.h), made where no level is loaded (the game's main menu, which draws a scene of
// its own: a frame under way is waited for).
std::mutex g_switch_mutex;

DWORD WINAPI start_core_main(LPVOID) {
    // (switched off again meanwhile: nothing started)
    if (!geometry::start_core(nullptr) && active::on()) LOG("path tracing: the core did not start: the game's own shadows");
    return 0;
}

void switch_on() {
    LOG("path tracing on (the game's renderer switched)");
    shader_dump::use_patched(true);
    active::set_on(true);
    // The core, and the kept meshes written to it, on a thread of its own: the game goes on meanwhile (its first frame
    // with a scene waits for the core to be ready, as at the game's start).
    if (HANDLE t = CreateThread(nullptr, 0, &start_core_main, nullptr, 0, nullptr))
        CloseHandle(t);
    else
        start_core_main(nullptr);
}

void switch_off() {
    LOG("path tracing off (the game's renderer switched): the game's own rendering, the core stopped");
    active::set_on(false);
    shader_dump::use_patched(false);
    // the render hooks' work under way finished first (the main menu draws a scene too)
    if (!active::wait_idle(5000)) LOG("path tracing: a frame's work still under way after 5 s: stopping anyway");
    // what the modules hold of the core's, before it and its textures go
    seam::on_core_stop();
    gi::on_core_stop();
    lights::on_core_stop();
    instances::on_core_stop();
    textures::on_core_stop();
    geometry::stop_core();  // (after a start under way)
}

}  // namespace

// Called by Ultimate ASI Loader after LoadLibrary, outside the loader lock, when the game's own code starts.
extern "C" __declspec(dllexport) void InitializeASI() {
    static LONG once = 0;
    if (InterlockedExchange(&once, 1) == 0) init();
}

// For a game that loads the plugin itself (OpenRFG64 VOM's renderer backend), after InitializeASI: 0 not started,
// 1 inactive (the log says why), 2 running.
extern "C" __declspec(dllexport) int rfgrt_state() { return int(g_state); }

// For a game that switches its renderer (OpenRFG64 VOM's RENDERER row; core/active.h). Before InitializeASI: the game
// switches, and path tracing starts on (1) or off (0); the plugin then keeps what a later start needs. Afterwards: a
// switch, made where no level is loaded (its main menu); the core starts on a thread of its own and stops at once. Returns whether path tracing is on (0 also when the plugin is inactive or the game did not say it switches).
extern "C" __declspec(dllexport) int rfgrt_set_active(int on) {
    if (g_state == 0) {
        active::set_switchable(on != 0);
        return on != 0;
    }
    if (g_state != 2 || !active::switchable()) return 0;
    std::lock_guard<std::mutex> lock(g_switch_mutex);
    const bool want = on != 0;
    if (active::on() != want) {
        if (want)
            switch_on();
        else
            switch_off();
    }
    return want ? 1 : 0;
}

// For a game with a DLSS setting of its own (OpenRFG64 VOM's DLSS row): the mode, in place of rfgrt.ini's DLSS.Mode
// (0 off, 1 DLAA, 2 quality, 3 balanced, 4 performance, 5 ultra performance; rfgrt_ipc::Block::dlss_mode). Before
// InitializeASI, or any time after: the running core switches at its next frame, and later cores start with it.
extern "C" __declspec(dllexport) void rfgrt_set_dlss_mode(int mode) {
    mode = clamp_dlss_mode(mode);
    const LONG before = InterlockedExchange(&g_dlss_mode, mode);
    if (g_state == 0) return;  // init() takes it
    rtlink::core_link().set_dlss_mode(mode);
    if (before != mode) LOG("DLSS: mode %d (the game's setting)", mode);
}

// For a game with a frame generation setting of its own (OpenRFG64 VOM's FRAME GENERATION row): DLSS Frame Generation on
// (1) or off (0), in place of rfgrt.ini's FrameGeneration.Enabled. Before InitializeASI, or any time after: from the next
// present (present/presenter.h; 64-bit builds).
extern "C" __declspec(dllexport) void rfgrt_set_frame_generation(int on) {
    InterlockedExchange(&g_frame_generation, on ? 1 : 0);
    if (g_state != 0) presenter::set_wanted(on != 0);
}

// For a game with seams for the plugin's hooks (OpenRFG64 VOM's renderer backend; hooks/binding.h): before
// InitializeASI.
extern "C" __declspec(dllexport) void rfgrt_set_binding(const rfgrt_binding* binding) {
    if (binding) hooks::set_binding(*binding);
}

// For a game whose particle renderer hands the particles that give light (OpenRFG64 VOM's, the screens'; hooks/binding.h
// rfgrt_screen_quad): while it draws them (mirror/screen_quads.h). Ignored unless rfgrt_screen_quads_on.
extern "C" __declspec(dllexport) void rfgrt_screen_quads(const rfgrt_screen_quad* quads, unsigned int count) {
    screen_quads::add(quads, count);
}

// Whether the path tracer takes them (GI.ScreenLight with a GI that traces): the game then gives those particles no light
// of its own while path tracing. From InitializeASI on.
extern "C" __declspec(dllexport) int rfgrt_screen_quads_on() { return screen_quads::enabled() ? 1 : 0; }

// OpenRFG (VOM): the game's point and spot lights, as VOM's render_lighting_passes would have drawn them (hooks/binding.h
// rfgrt_scene_light), for the path tracer to light the frame with (mirror/traced_lights.h). Asked through
// rfgrt_scene_lights_on: while it answers 1, the renderer draws no light pass for them.
extern "C" __declspec(dllexport) void rfgrt_scene_lights(const rfgrt_scene_light* lights, unsigned int count) {
    traced_lights::add(lights, count);
}
extern "C" __declspec(dllexport) int rfgrt_scene_lights_on() { return traced_lights::enabled() && active::on() ? 1 : 0; }

// For a game that hazes its sky and landmarks itself (OpenRFG64's rl_scene_renderer.cpp, [graphics] sky_haze): nonzero
// when the core's fog (Fog.SkyHaze) did that over about the last frame. Call once a frame.
extern "C" __declspec(dllexport) int rfgrt_sky_hazed() { return gi::sky_hazed() ? 1 : 0; }

// For a game with a free camera of its own to offer (OpenRFG64 VOM's debug menu: its FREE CAMERA row flies this one when
// it is available): the fly camera (dev/fly_camera.h; FlyCamera.Enabled), from InitializeASI on. available: 1 when it is
// on (not the scripted test); flying: 1 now; request: starts it (1; in single-player gameplay) or ends it (0) at the end
// of the next frame, as its key does; set_hold, any time: while `menu_has_input` answers true (the game's own menu has
// the keyboard and the mouse), the view stays where it is, the game gets its input and the key does nothing.
extern "C" __declspec(dllexport) int rfgrt_fly_camera_available() { return fly_camera::available() ? 1 : 0; }
extern "C" __declspec(dllexport) int rfgrt_fly_camera_flying() { return fly_camera::flying() ? 1 : 0; }
extern "C" __declspec(dllexport) void rfgrt_fly_camera_request(int on) { fly_camera::request(on != 0); }
extern "C" __declspec(dllexport) void rfgrt_fly_camera_set_hold(bool (*menu_has_input)()) { fly_camera::set_hold(menu_has_input); }

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID reserved) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_module = module;
        DisableThreadLibraryCalls(module);
    } else if (reason == DLL_PROCESS_DETACH && reserved != nullptr) {
        session::on_process_exit();  // process is terminating: flush what is buffered
    }
    return TRUE;
}
