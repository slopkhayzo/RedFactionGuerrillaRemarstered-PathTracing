#include "core/config.h"

#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cwctype>

namespace {

std::wstring env_name(const wchar_t* section, const wchar_t* key) {
    std::wstring n = L"RFGRT_";
    for (const wchar_t* p = section; *p; ++p) n += wchar_t(towupper(*p));
    n += L'_';
    for (const wchar_t* p = key; *p; ++p) n += wchar_t(towupper(*p));
    return n;
}

bool env_value(const wchar_t* section, const wchar_t* key, std::wstring& out) {
    wchar_t buf[1024];
    DWORD n = GetEnvironmentVariableW(env_name(section, key).c_str(), buf, 1024);
    if (n == 0 || n >= 1024) return false;
    out.assign(buf, n);
    return true;
}

std::wstring get_string(const std::wstring& ini, const wchar_t* section, const wchar_t* key, const wchar_t* def) {
    std::wstring v;
    if (env_value(section, key, v)) return v;
    wchar_t buf[1024];
    GetPrivateProfileStringW(section, key, def, buf, 1024, ini.c_str());
    return buf;
}

int get_int(const std::wstring& ini, const wchar_t* section, const wchar_t* key, int def) {
    std::wstring v = get_string(ini, section, key, L"");
    return v.empty() ? def : _wtoi(v.c_str());
}

double get_double(const std::wstring& ini, const wchar_t* section, const wchar_t* key, double def) {
    std::wstring v = get_string(ini, section, key, L"");
    return v.empty() ? def : _wtof(v.c_str());
}

std::vector<double> get_list(const std::wstring& ini, const wchar_t* section, const wchar_t* key) {
    std::vector<double> out;
    std::wstring v = get_string(ini, section, key, L"");
    for (size_t pos = 0; pos < v.size();) {
        size_t end = v.find_first_of(L",; ", pos);
        if (end == std::wstring::npos) end = v.size();
        if (end > pos) out.push_back(_wtof(v.substr(pos, end - pos).c_str()));
        pos = end + 1;
    }
    return out;
}

std::string narrow(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), int(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(size_t(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), int(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

}  // namespace

Config load_config(const std::wstring& ini) {
    Config c;
    c.ini_path = ini;
    c.enabled = get_int(ini, L"General", L"Enabled", 1) != 0;
    c.output_dir = get_string(ini, L"General", L"OutputDir", L"");
    c.keep_sessions = get_int(ini, L"General", L"KeepSessions", 10);
    c.clb_pattern = get_int(ini, L"Render", L"ClbPattern", 0);
    c.pattern_from_s = get_double(ini, L"Render", L"PatternFromSeconds", 0);
    c.skip_cascades = get_int(ini, L"Render", L"SkipCascades", 0) != 0;
    c.debug_view = get_int(ini, L"Render", L"DebugView", 0);
    c.host_enabled = get_int(ini, L"Host", L"Enabled", 0) != 0;
    c.host_mode = get_int(ini, L"Host", L"Mode", 1);
    c.host_path = get_string(ini, L"Host", L"Path", L"");
    c.ring_mb = get_int(ini, L"Host", L"RingMB", 32);
    c.host_wait_ms = get_double(ini, L"Host", L"WaitMs", 50.0);
    c.host_dred = get_int(ini, L"Host", L"Dred", 1) != 0;
    c.mirror_enabled = get_int(ini, L"Mirror", L"Enabled", 1) != 0;
    c.max_instances = get_int(ini, L"Mirror", L"MaxInstances", 65536);
    c.skinning = get_int(ini, L"Mirror", L"Skinning", 1) != 0;
    c.glass = get_int(ini, L"Mirror", L"Glass", 1) != 0;
    c.terrain_chunks = get_int(ini, L"Mirror", L"TerrainChunks", 1) != 0;
    c.tlas_fast_trace = get_int(ini, L"Mirror", L"TlasFastTrace", 1) != 0;
    c.shadow_rays = get_int(ini, L"Shadows", L"Rays", 2);
    c.shadow_sun_angle = get_double(ini, L"Shadows", L"SunAngle", 0.5);
    c.shadow_filter_radius = get_int(ini, L"Shadows", L"FilterRadius", 2);
    c.shadow_history = get_int(ini, L"Shadows", L"History", 12);
    c.shadow_terminator_skip = get_double(ini, L"Shadows", L"TerminatorSkip", 0.5);
    c.shadow_specular = get_double(ini, L"Shadows", L"Specular", 0.0);
    c.ao_enabled = get_int(ini, L"AO", L"Enabled", 1) != 0;
    c.ao_rays = get_int(ini, L"AO", L"Rays", 2);
    c.ao_radius = get_double(ini, L"AO", L"Radius", 2.0);
    c.ao_with_gi = get_int(ini, L"AO", L"WithGI", 0) != 0;
    c.geometry_census = get_int(ini, L"Telemetry", L"GeometryCensus", 0) != 0;
    c.dump_shaders = get_int(ini, L"Telemetry", L"DumpShaders", 0) != 0;
    c.gi_enabled = get_int(ini, L"GI", L"Enabled", 0) != 0;
    c.gi_debug = get_int(ini, L"GI", L"Debug", 0);
    c.gi_rays = get_int(ini, L"GI", L"Rays", 2);
    c.gi_length = get_double(ini, L"GI", L"Length", 500.0);
    c.gi_albedo = get_double(ini, L"GI", L"Albedo", 0.35);
    c.gi_textures = get_int(ini, L"GI", L"Textures", 1) != 0;
    c.gi_history = get_int(ini, L"GI", L"History", 24);
    c.gi_filter_radius = get_int(ini, L"GI", L"FilterRadius", 3);
    c.gi_bounce = get_double(ini, L"GI", L"Bounce", 1.0);
    c.gi_sun_bounce_albedo = get_double(ini, L"GI", L"SunBounceAlbedo", 0.2);
    c.gi_shade_bounce_albedo = get_double(ini, L"GI", L"ShadeBounceAlbedo", 0.3);
    c.gi_screen_light = get_double(ini, L"GI", L"ScreenLight", 1.0);
    c.gi_cache = get_int(ini, L"GI", L"Cache", 1) != 0;
    c.gi_glass = get_int(ini, L"GI", L"Glass", 1) != 0;
    c.gi_frosted_glass = get_int(ini, L"GI", L"FrostedGlass", 1) != 0;
    c.gi_window_tint = get_int(ini, L"GI", L"WindowTint", 1) != 0;
    c.gi_glass_tint = get_double(ini, L"GI", L"GlassTint", 1.0);
    c.gi_rim_light = get_double(ini, L"GI", L"RimLight", 0.0);
    c.gi_emissive = get_double(ini, L"GI", L"Emissive", 6.0);
    c.gi_glow = get_double(ini, L"GI", L"Glow", 0.0);
    c.gi_effect_glow = get_double(ini, L"GI", L"EffectGlow", 3.0);
    c.gi_clamp = get_double(ini, L"GI", L"Clamp", 16.0);
    c.gi_emitters = get_int(ini, L"GI", L"Emitters", 1) != 0;
    c.gi_emitter_light = get_double(ini, L"GI", L"EmitterLight", 1.0);
    c.gi_emitter_mesh = get_double(ini, L"GI", L"EmitterMesh", 1.0);
    c.gi_emitter_saturation = std::clamp(get_double(ini, L"GI", L"EmitterSaturation", 0.5), 0.0, 1.0);
    c.gi_emitter_min_radius = std::clamp(get_double(ini, L"GI", L"EmitterMinRadius", 0.3), 0.0, 2.0);
    c.gi_self_lit = get_double(ini, L"GI", L"SelfLit", 0.5);
    c.gi_screens = narrow(get_string(ini, L"GI", L"Screens", L"screen,monitor,display,metal_wksgj001,metal_wkjhy001"));
    c.gi_cloud_shadows = get_int(ini, L"GI", L"CloudShadows", 1) != 0;
    c.gi_terrain_albedo = get_list(ini, L"GI", L"TerrainAlbedo");
    c.fog_enabled = get_int(ini, L"Fog", L"Enabled", 1) != 0;
    c.tonemap_bloom = get_double(ini, L"Tonemap", L"Bloom", 0.0);
    c.tonemap_eye_adaptation_dark = get_double(ini, L"Tonemap", L"EyeAdaptationDark", 1.0);
    c.tonemap_filmic = std::clamp(get_double(ini, L"Tonemap", L"Filmic", 0.5), 0.0, 1.0);
    c.tonemap_filmic_exposure = std::clamp(get_double(ini, L"Tonemap", L"FilmicExposure", 1.0), 0.25, 4.0);
    c.particles_always_on_top_with_sky = get_int(ini, L"Particles", L"AlwaysOnTopWithSky", 1) != 0;
    c.particles_with_sky_effects = narrow(get_string(ini, L"Particles", L"WithSkyEffects", L"env_gust,env_dust_camera"));
    c.particles_lights = get_int(ini, L"Particles", L"Lights", 1) != 0;
    c.particles_light_brightness = get_double(ini, L"Particles", L"LightBrightness", 1.0);
    c.particles_no_light_effects = narrow(get_string(ini, L"Particles", L"NoLightEffects", L"news_kiosk,_screen_,_scrn_"));
    c.fog_sun_share = get_double(ini, L"Fog", L"SunShare", 0.65);
    c.fog_anisotropy = get_double(ini, L"Fog", L"Anisotropy", 0.25);
    c.fog_near = get_double(ini, L"Fog", L"Near", 0.5);
    c.fog_history = get_int(ini, L"Fog", L"History", 20);
    c.fog_rays = get_int(ini, L"Fog", L"Rays", 1);
    c.fog_filter = get_int(ini, L"Fog", L"Filter", 1) != 0;
    c.fog_walls = get_int(ini, L"Fog", L"Walls", 1) != 0;
    c.fog_glass = get_int(ini, L"Fog", L"Glass", 1) != 0;
    c.fog_indoor_dust = get_double(ini, L"Fog", L"IndoorDust", 0.15);
    c.fog_indoor_dust_light = get_double(ini, L"Fog", L"IndoorDustLight", 1.0);
    c.fog_sky_haze = get_int(ini, L"Fog", L"SkyHaze", 1) != 0;
    c.fog_bounce = get_double(ini, L"Fog", L"Bounce", 0.0);  // OpenRFG (VOM)
    c.fog_lights_surfaces = get_double(ini, L"Fog", L"LightsSurfaces", 0.0);  // OpenRFG (VOM)
    c.fog_lights_history = get_int(ini, L"Fog", L"LightsHistory", 0);  // OpenRFG (VOM)
    c.fog_lights = get_double(ini, L"Fog", L"Lights", 1.0);  // OpenRFG (VOM)
    c.gi_denoiser = get_int(ini, L"GI", L"Denoiser", 2);
    c.dlss_mode = get_int(ini, L"DLSS", L"Mode", 1);
    c.fg_enabled = get_int(ini, L"FrameGeneration", L"Enabled", 0) != 0;
    c.fg_presenter = get_int(ini, L"FrameGeneration", L"Presenter", 0) != 0;
    c.fg_test_focus = get_int(ini, L"FrameGeneration", L"TestFocus", 0) != 0;
    c.menu_rows = get_int(ini, L"Menu", L"Rows", 1) != 0;
    c.gi_sky_drawn = get_double(ini, L"GI", L"SkyDrawn", 1.0);
    c.gi_sky = get_double(ini, L"GI", L"Sky", 1.0);
    c.refl_enabled = get_int(ini, L"Reflections", L"Enabled", 0) != 0;
    c.refl_length = get_double(ini, L"Reflections", L"Length", 500.0);
    c.refl_gloss = get_double(ini, L"Reflections", L"Gloss", 32.0);
    c.refl_gloss_scale = get_double(ini, L"Reflections", L"GlossScale", 1.0);
    c.refl_glass = get_int(ini, L"Reflections", L"Glass", 1) != 0;
    c.refl_glass_f0 = get_double(ini, L"Reflections", L"GlassReflectance", 0.08);
    c.refl_glass_opacity = get_double(ini, L"Reflections", L"GlassOpacity", 0.8);
    if (!(c.refl_glass_opacity >= 0.0)) c.refl_glass_opacity = 0.0;
    if (c.refl_glass_opacity > 1.0) c.refl_glass_opacity = 1.0;
    c.refl_history = get_int(ini, L"Reflections", L"History", 6);
    c.refl_filter_radius = get_int(ini, L"Reflections", L"FilterRadius", 1);
    c.refl_blur_distance = get_double(ini, L"Reflections", L"BlurDistance", 30.0);
    c.lights_enabled = get_int(ini, L"Lights", L"Enabled", 0) != 0;
    c.lights_max = get_int(ini, L"Lights", L"Max", 16);
    c.lights_fixture = get_double(ini, L"Lights", L"Fixture", 0.3);
    c.lights_path_traced = get_int(ini, L"Lights", L"PathTraced", 0) != 0;
    c.lights_headlights = get_int(ini, L"Lights", L"Headlights", 4);
    c.lights_headlight_brightness = get_double(ini, L"Lights", L"HeadlightBrightness", 1.6);
    c.auto_load_save = get_int(ini, L"Test", L"AutoLoadSave", 0) != 0;
    c.block_save_writes = get_int(ini, L"Test", L"BlockSaveWrites", 0) != 0;
    c.god_mode = get_int(ini, L"Test", L"GodMode", 0) != 0;
    c.ignore_focus = get_int(ini, L"Test", L"IgnoreFocus", 0) != 0;
    c.test_headlights_always = get_int(ini, L"Test", L"HeadlightsAlways", 0) != 0;
    c.exit_after_main_menu_s = get_int(ini, L"Test", L"ExitAfterMainMenuSeconds", 0);
    c.exit_after_gameplay_s = get_int(ini, L"Test", L"ExitAfterGameplaySeconds", 0);
    c.quit_after_gameplay_s = get_int(ini, L"Test", L"QuitAfterGameplaySeconds", 0);
    c.exit_after_s = get_int(ini, L"Test", L"ExitAfterSeconds", 0);
    c.shots_at = get_list(ini, L"Test", L"ShotsAt");
    c.kill_host_at_s = get_double(ini, L"Test", L"KillHostAtSeconds", 0);
    c.input_script = get_string(ini, L"Test", L"InputScript", L"");
    c.time_of_day = get_int(ini, L"Test", L"TimeOfDay", -1);
    c.test_display_rows = narrow(get_string(ini, L"Test", L"DisplayRows", L""));
    c.test_miss_every = get_int(ini, L"Test", L"MissEvery", 0);
    c.test_fog_density = get_double(ini, L"Test", L"FogDensity", 1.0);
    c.probe_key = get_int(ini, L"Test", L"ProbeKey", 0x2D);
    c.probe_at_s = get_double(ini, L"Test", L"ProbeAt", 0);
    c.probe_at_frame = get_int(ini, L"Test", L"ProbeAtFrame", -1);
    c.probe_pixel = get_list(ini, L"Test", L"ProbePixel");
    c.probes = narrow(get_string(ini, L"Test", L"Probes", L""));
    c.vanilla_key = get_int(ini, L"Test", L"VanillaKey", 0x7A);
    c.vanilla_at = get_list(ini, L"Test", L"VanillaAt");
    c.glass_refl_at = get_list(ini, L"Test", L"GlassReflectionsAt");
    c.vehicle_glass_at = get_list(ini, L"Test", L"VehicleGlassAt");
    c.wrecking_crew = narrow(get_string(ini, L"Test", L"WreckingCrew", L""));
    c.fly_camera = get_int(ini, L"FlyCamera", L"Enabled", 0) != 0;
    c.fly_camera_key = get_int(ini, L"FlyCamera", L"Key", 0x79);
    if (c.fly_camera_key < 1 || c.fly_camera_key > 0xFE) c.fly_camera_key = 0x79;
    c.fly_camera_speed = get_int(ini, L"FlyCamera", L"Speed", 10);
    if (c.fly_camera_speed < 1) c.fly_camera_speed = 1;
    c.fly_camera_look_speed = get_int(ini, L"FlyCamera", L"LookSpeed", 100);
    if (c.fly_camera_look_speed < 1) c.fly_camera_look_speed = 1;
    c.fly_camera_hide_hud = get_int(ini, L"FlyCamera", L"HideHud", 1) != 0;
    c.test_fly_camera = get_int(ini, L"Test", L"FlyCamera", 0) != 0;
    c.screenshot_key = get_int(ini, L"Screenshot", L"Key", 0);
    if (c.screenshot_key < 0 || c.screenshot_key > 0xFE) c.screenshot_key = 0;
    c.screenshot_folder = get_string(ini, L"Screenshot", L"Folder", L"");
    c.test_screenshot_key_at = get_list(ini, L"Test", L"ScreenshotKeyAt");
    return c;
}

std::string describe(const Config& c) {
    char buf[6144];
    std::string shots, key_shots;
    for (double s : c.shots_at) {
        char t[32];
        snprintf(t, sizeof(t), "%s%g", shots.empty() ? "" : ",", s);
        shots += t;
    }
    for (double s : c.test_screenshot_key_at) {
        char t[32];
        snprintf(t, sizeof(t), "%s%g", key_shots.empty() ? "" : ",", s);
        key_shots += t;
    }
    snprintf(buf, sizeof(buf),
             "Enabled=%d KeepSessions=%d | Render: ClbPattern=%d PatternFromSeconds=%g SkipCascades=%d DebugView=%d | Host: Enabled=%d "
             "Mode=%d Path=%s RingMB=%d WaitMs=%g | Mirror: Enabled=%d MaxInstances=%d Skinning=%d Glass=%d TerrainChunks=%d TlasFastTrace=%d | Shadows: Rays=%d SunAngle=%g FilterRadius=%d History=%d Specular=%g TerminatorSkip=%g | AO: Enabled=%d Rays=%d Radius=%g WithGI=%d | GI: Enabled=%d Debug=%d Rays=%d Length=%g Albedo=%g Textures=%d History=%d FilterRadius=%d Bounce=%g SunBounceAlbedo=%g ShadeBounceAlbedo=%g ScreenLight=%g Sky=%g SkyDrawn=%g Cache=%d Glass=%d FrostedGlass=%d WindowTint=%d GlassTint=%g RimLight=%g CloudShadows=%d Emissive=%g Glow=%g SelfLit=%g Clamp=%g Emitters=%d EmitterLight=%g EmitterMesh=%g Denoiser=%d | DLSS: Mode=%d | FrameGeneration: Enabled=%d Presenter=%d TestFocus=%d | Menu: Rows=%d | Fog: Enabled=%d SunShare=%g Anisotropy=%g Near=%g History=%d Rays=%d Filter=%d Walls=%d Glass=%d IndoorDust=%g IndoorDustLight=%g SkyHaze=%d Bounce=%g LightsSurfaces=%g LightsHistory=%d Lights=%g (Test.FogDensity %g) | Tonemap: Bloom=%g EyeAdaptationDark=%g Filmic=%g FilmicExposure=%g | Particles: AlwaysOnTopWithSky=%d WithSkyEffects=%s Lights=%d LightBrightness=%g NoLightEffects=%s | Reflections: Enabled=%d Length=%g Gloss=%g GlossScale=%g History=%d FilterRadius=%d Glass=%d GlassReflectance=%g GlassOpacity=%g BlurDistance=%g | Lights: Enabled=%d Max=%d Fixture=%g PathTraced=%d Headlights=%d HeadlightBrightness=%g | Telemetry: GeometryCensus=%d | Test: AutoLoadSave=%d BlockSaveWrites=%d GodMode=%d IgnoreFocus=%d "
             "ExitAfterMainMenuSeconds=%d ExitAfterGameplaySeconds=%d QuitAfterGameplaySeconds=%d ExitAfterSeconds=%d ShotsAt=%s KillHostAtSeconds=%g InputScript=%s TimeOfDay=%d DisplayRows=%s MissEvery=%d ProbeKey=0x%X ProbeAt=%g VanillaKey=0x%X WreckingCrew=%s FlyCamera=%d ScreenshotKeyAt=%s | FlyCamera: Enabled=%d Key=0x%X Speed=%d LookSpeed=%d HideHud=%d | Screenshot: Key=0x%X Folder=%s",
             c.enabled, c.keep_sessions, c.clb_pattern, c.pattern_from_s, c.skip_cascades, c.debug_view, c.host_enabled, c.host_mode,
             c.host_path.empty() ? "(default)" : narrow(c.host_path).c_str(), c.ring_mb, c.host_wait_ms, c.mirror_enabled, c.max_instances, c.skinning, c.glass, c.terrain_chunks, c.tlas_fast_trace, c.shadow_rays, c.shadow_sun_angle, c.shadow_filter_radius, c.shadow_history, c.shadow_specular, c.shadow_terminator_skip, c.ao_enabled, c.ao_rays, c.ao_radius, c.ao_with_gi, c.gi_enabled, c.gi_debug, c.gi_rays, c.gi_length, c.gi_albedo, c.gi_textures, c.gi_history, c.gi_filter_radius, c.gi_bounce, c.gi_sun_bounce_albedo, c.gi_shade_bounce_albedo, c.gi_screen_light, c.gi_sky, c.gi_sky_drawn, c.gi_cache, c.gi_glass, c.gi_frosted_glass, c.gi_window_tint, c.gi_glass_tint, c.gi_rim_light, int(c.gi_cloud_shadows), c.gi_emissive, c.gi_glow, c.gi_self_lit, c.gi_clamp, int(c.gi_emitters), c.gi_emitter_light, c.gi_emitter_mesh, c.gi_denoiser, c.dlss_mode, int(c.fg_enabled), int(c.fg_presenter), int(c.fg_test_focus), int(c.menu_rows), c.fog_enabled, c.fog_sun_share, c.fog_anisotropy, c.fog_near, c.fog_history, c.fog_rays, int(c.fog_filter), int(c.fog_walls), int(c.fog_glass), c.fog_indoor_dust, c.fog_indoor_dust_light, int(c.fog_sky_haze), c.fog_bounce, c.fog_lights_surfaces, c.fog_lights_history, c.fog_lights, c.test_fog_density, c.tonemap_bloom, c.tonemap_eye_adaptation_dark, c.tonemap_filmic, c.tonemap_filmic_exposure, int(c.particles_always_on_top_with_sky), c.particles_with_sky_effects.c_str(), int(c.particles_lights), c.particles_light_brightness, c.particles_no_light_effects.c_str(), c.refl_enabled, c.refl_length, c.refl_gloss, c.refl_gloss_scale, c.refl_history, c.refl_filter_radius, c.refl_glass, c.refl_glass_f0, c.refl_glass_opacity, c.refl_blur_distance, c.lights_enabled, c.lights_max, c.lights_fixture, int(c.lights_path_traced), c.lights_headlights, c.lights_headlight_brightness, c.geometry_census, c.auto_load_save, c.block_save_writes,
             c.god_mode, c.ignore_focus, c.exit_after_main_menu_s, c.exit_after_gameplay_s, c.quit_after_gameplay_s, c.exit_after_s, shots.c_str(),
             c.kill_host_at_s, c.input_script.empty() ? "(none)" : narrow(c.input_script).c_str(), c.time_of_day,
             c.test_display_rows.empty() ? "(none)" : c.test_display_rows.c_str(),
             c.test_miss_every, c.probe_key, c.probe_at_s, c.vanilla_key, c.wrecking_crew.empty() ? "(none)" : c.wrecking_crew.c_str(),
             int(c.test_fly_camera), key_shots.empty() ? "(none)" : key_shots.c_str(), int(c.fly_camera), c.fly_camera_key,
             c.fly_camera_speed, c.fly_camera_look_speed, int(c.fly_camera_hide_hud), c.screenshot_key,
             c.screenshot_folder.empty() ? "(default)" : narrow(c.screenshot_folder).c_str());
    return buf;
}
