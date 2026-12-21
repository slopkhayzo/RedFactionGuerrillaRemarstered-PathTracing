#pragma once
#include <string>
#include <vector>

// Settings from scripts\rfgrt.ini; an environment variable RFGRT_<SECTION>_<KEY> overrides any of them (the test
// scripts configure runs that way).
struct Config {
    std::wstring ini_path;

    // [General]
    bool enabled = true;
    std::wstring output_dir;  // session folders; empty: <plugin folder>\rfgrt_runs
    int keep_sessions = 10;   // older session folders are deleted at start (0 keeps all)

    // [Render]
    int clb_pattern = 0;          // test pattern into ClbTexture: 1 the sun-shadow channel (G), 2 AO (R), 3 both
    double pattern_from_s = 0;    // gameplay seconds before the pattern (or the host's result) is applied
    bool skip_cascades = false;   // the shadow cascades get no casters (needs something to fill ClbTexture; cloud shadows stay)
    int debug_view = 0;           // the core's result over the presented frame: 1 the comparison with the game's (depth or
                                  // shadows), 2 the ambient occlusion (shadowed parts red); 3 the game's lit colour the
                                  // rays read for their hits (the capture at the end of its lighting passes); 4 the path-traced irradiance (GI) the
                                  // patched shaders read, the light alone

    // [Host]
    bool host_enabled = false;    // run rfgrt_host.exe (64-bit) and apply its result to ClbTexture
    int host_mode = 1;            // what the core computes: 1 a pattern from the game's depth, 2 the depth compare, 3 sun shadows
    std::wstring host_path;       // empty: <plugin folder>\rfgrt\rfgrt_host.exe
    int ring_mb = 32;             // the scene ring between the plugin and the core (rounded up to a power of two)
    double host_wait_ms = 50.0;   // the most a frame waits for the core to queue it (a miss: the core's last result)
    bool host_dred = true;        // the core's device keeps Direct3D 12's removed-device data, logged if it is lost

    // [Mirror]
    bool mirror_enabled = true;   // with the core: every mesh the game creates goes to the core (acceleration structures)
    int max_instances = 32768;    // render instances per frame scene
    bool skinning = true;         // skinned instances' bone palettes go to the core, which poses them (else: bind pose)
    bool glass = true;            // rays go through glass and other transparent materials (0: everything stops them)
    bool terrain_chunks = true;   // terrain chunk by chunk, only the chunks the game draws (0: each subzone's height mesh whole)
    bool tlas_fast_trace = true;  // the frame's TLAS built for fast tracing (0: for a fast build)

    // [Shadows] (Host.Mode=3)
    int shadow_rays = 2;          // rays per pixel and frame toward the sun, spread over its disk
    double shadow_sun_angle = 0.5;  // the sun's angular radius in degrees: the softness of penumbrae
    int shadow_filter_radius = 2;   // the spatial filter's radius in pixels (2: 5x5)
    double shadow_terminator_skip = 0.5;  // OpenRFG (VOM) Shadows.TerminatorSkip (m; 0: off)
    int shadow_history = 12;        // frames the temporal accumulation averages at most (1: none)
    double shadow_specular = 0.0;   // the sun's specular a surface in full shadow keeps where the core traced it (the game's
                                    // shaders keep 0.05: its highlights then shine in the dark of path-traced interiors;
                                    // patch/shadow_floor.h)

    // [AO] (Host.Mode=3): ray-traced ambient occlusion into ClbTexture's R, in place of the game's SSAO
    bool ao_enabled = true;
    int ao_rays = 2;                // rays per pixel and frame over the hemisphere
    double ao_radius = 2.0;         // their length in metres: how far away a surface still occludes
    bool ao_with_gi = false;        // also with GI.Enabled=1 (whose irradiance already holds the occlusion: R is 1 without)

    // [Telemetry]
    bool geometry_census = false;  // log every mesh the renderer creates, by creator and vertex layout
    bool dump_shaders = false;     // save the bytecode of the shaders KAIKO's layer loads by name, into the run folder

    // [GI] global illumination through the game's shading (render/gi.h)
    bool gi_enabled = false;       // lit base-pass shaders patched to read their ambient from the irradiance texture
    int gi_debug = 0;              // 1: that texture magenta (coverage), 2: nothing traced, the game's own ambient (identity check),
                                   // 3: no ambient at all (black, alpha 1): only the direct light, glows and fog stay
    int gi_rays = 2;               // path-traced rays per pixel and frame (with the core, Host.Mode=3)
    double gi_length = 60.0;       // their length in metres
    double gi_albedo = 0.35;       // the albedo of the surfaces they hit where their material is not known (no texture)
    bool gi_textures = true;       // the materials' diffuse maps for the rays' hits (reflections, GI off screen): copied to
                                   // the core at 256 texels (0: every hit the plain grey of GI.Albedo)
    int gi_history = 24;           // the most frames averaged
    int gi_filter_radius = 3;      // the spatial filter's radius in pixels
    double gi_bounce = 1.0;        // the bounced light's scale: taste, 1 is as traced
    // The least albedo a sunlit surface bounces the sun with (GI.SunBounceAlbedo): the game's textures are authored dark
    // under a very bright sun (its terrain sends on about 0.03 of the sun it gets, real ground 0.15 to 0.3), so the light
    // sunlit surfaces bounce is scaled as if no material were darker than this (at most 32 times); 0: as the game draws
    // them. Only the sunlit surfaces' light: the shaded ones' stays as traced.
    double gi_sun_bounce_albedo = 0.2;
    // The least albedo a surface in shade passes on the light it gets with (GI.ShadeBounceAlbedo): the second and later
    // bounces (an overhang's ceiling onto its floor, the light through a room), scaled as GI.SunBounceAlbedo scales the
    // sunlit surfaces' (at most 32 times); at most 0.5, as those bounces feed back; 0: as the game draws them. Equal to
    // GI.SunBounceAlbedo, the rays need not ask whether the sun reaches what they hit.
    double gi_shade_bounce_albedo = 0.2;
    // The particles that give light (GI.ScreenLight: the screens' particles, as VOM's particle renderer hands them, or the
    // plugins' particle hook, Particles.NoLightEffects' effects: render/particle_lights.h; mirror/screen_quads.h): their
    // light in the GI, times what the game draws them with (1 as drawn; 0: they light nothing, and none are taken).
    double gi_screen_light = 1.0;
    double gi_sky_drawn = 1.0;    // the sky rays that get out see: 0 the game's ambient colour, 1 the drawn sky's colour at
                                  // the ambient's brightness, 2 the drawn sky as it is (about 4x darker); between: blends
    int gi_denoiser = 2;          // the GI's denoiser: 0 one 7x7 pass, 1 an edge-avoiding wavelet over ~61 x 61 pixels, 2 DLSS
                                  // Ray Reconstruction (NVIDIA RTX; elsewhere, and in builds without the SDK, the wavelet)
    int dlss_mode = 1;            // DLSS.Mode, with Denoiser=2: 0 off (the wavelet), 1 DLAA, 2 quality, 3 balanced,
                                  // 4 performance, 5 ultra performance (the GI traced at a share of the frame, upscaled)
    bool fg_enabled = false;      // FrameGeneration.Enabled: DLSS Frame Generation (64-bit; present/presenter.h)
    bool fg_presenter = false;    // FrameGeneration.Presenter: the presenter without generation (a test of its presents)
    bool fg_test_focus = false;   // FrameGeneration.TestFocus: (the 32-bit plugin's rfgrt_present.exe) the focus answered as
                                  // its window's always, so that DLSS-G generates in unattended runs (a test)

    // [Menu]
    bool menu_rows = true;        // Menu.Rows: the display menu's RENDERER, DLSS and FRAME GENERATION rows (menu/display_rows.h)
    bool gi_cache = true;         // the world radiance cache: the light of surfaces seen on screen, for rays hitting them later
    bool gi_glass = true;         // the game's plain glass (windows, shards) lit by the path tracer: its shadow, the light
                                  // around it (patch/glass.h; 0: the glass's own light, no shadow)
    std::vector<double> gi_terrain_albedo;  // GI.TerrainAlbedo: r, g, b the rays give the terrain where nothing better is
                                            // known (default 0.032, 0.010, 0.002: the soil as the game draws it)
    bool gi_window_tint = true;   // the clear glass tints the sun's light through it, texel by texel (GI.WindowTint)
    double gi_glass_tint = 1.0;   // OpenRFG64: what is seen through clear glass takes its colour (GI.GlassTint; 0: none)
    bool gi_cloud_shadows = true; // the game's cloud shadows on the sunlight of the GI's hits, the fog and the glass (the
                                  // direct sunlight has them from the game's ClbTexture either way)
    double gi_emissive = 6.0;     // OpenRFG64: the light the solid emitters (rfg-lightsource: lamps, screens) give the rays,
                                  // times their texture (the game's units: 4 a fully self-lit rfg-standard; 0 none)
    bool gi_emitters = true;        // OpenRFG64 GI.Emitters: glowing particles, coronas and meshes light the rays (render/emitters.h)
    double gi_emitter_light = 1.0;  // GI.EmitterLight: their light's scale
    double gi_emitter_mesh = 1.0;   // GI.EmitterMesh: the glowing meshes' (lamps, screens)
    double gi_emitter_saturation = 0.5;  // GI.EmitterSaturation: their light's colour kept (0 grey, 1 their own)
    double gi_emitter_min_radius = 0.3;  // GI.EmitterMinRadius: the least size (m) a light counts as (no blow-out beside it)
    double gi_clamp = 16.0;       // OpenRFG64 GI.Clamp: the most luminance one GI or reflection ray brings back (0: none)
    // OpenRFG64 GI.Screens: texture names (pieces of them, comma-separated, any case) of screens that give off light
    std::string gi_screens = "screen,monitor,display,metal_wksgj001,metal_wkjhy001";
    double gi_self_lit = 0.5;     // OpenRFG64 GI.SelfLit: materials at least this self-illuminated are emitters too (0: none)
    double gi_effect_glow = 3.0;  // OpenRFG64: the same for glowing effect surfaces (rfg-vfx-shield, -mask-scroll-a/b, -anim-fade)
    double gi_glow = 0.0;         // the same for the glow halos the rays cross (rfg-vfx-glow, -glow2, -light-cone)
    double gi_rim_light = 0.0;    // the characters' cloth's rim light (a glow along their edges turned from the sun,
                                  // patch/rim_light.h) where the path tracer lights them: 0 none, 1 the game's
    bool gi_frosted_glass = true; // the patterned glass (rfg-eosglass) diffuses the light through it: no sunlight through
                                  // it, its panes glowing on their other side with it (0: a share of the sun through each)
    double gi_sky = 1.0;           // the sky's light (the game's ambient colour as the sky's radiance): 0 none, 1 the game's

    // [Fog] the game's fog made volumetric (with GI): its density, height falloff, start and colour, lit where the sun
    // and the sky reach it (light shafts, shadowed fog, darker indoors), in place of the game's over the lit opaque scene
    // (patch/fog.h); the plain glass takes it too, at its own depth (patch/glass.h); the other transparents keep the game's
    bool fog_enabled = true;
    double fog_sun_share = 0.65;   // the share of the fog's colour the sun gives (the rest the sky): fog where both reach
                                   // is the game's colour
    double fog_anisotropy = 0.25;  // how much more of the sun's share the fog scatters toward the sun than away from it
                                   // (Henyey-Greenstein g: 0 even; the shafts stand out more looking toward the sun)
    double fog_near = 0.5;         // the share kept of the fog the game leaves out near the camera (within its start:
                                   // 15 to 30 m of its daytime fog): 0 the game's (none), 1 the fog from the camera on
    int fog_history = 20;          // the most frames each froxel's light is averaged over (more: smoother, slower to follow)
    int fog_rays = 1;              // rays from each froxel a frame, 1 to 4 (4 anyway while it has no history yet)
    bool fog_filter = true;        // each froxel's light averaged with its neighbours' across the screen (a 3x3 tent)
    bool fog_walls = true;         // the froxels' points behind the scene's surfaces left out of their light (a froxel
                                   // across a wall no longer brings the lit fog beyond it into a dark room)
    bool fog_glass = true;         // the plain glass fogged by it at its own depth (patch/glass.h); 0: the game's fog on it
    // OpenRFG64: dust in the air where the sky is hidden (indoors, under roofs), lit by the sun through the windows and
    // the grates (light shafts) and dimly by the sky: the share of the light it takes over 10 m (0: none, at most 0.9)
    double fog_indoor_dust = 0.15;
    double fog_indoor_dust_light = 1.0;  // how bright that dust shines in the light that reaches it (0 to 10)
    bool fog_sky_haze = true;  // OpenRFG64 Fog.SkyHaze: the sky fogged as the terrain at the far plane (fog_apply.hlsl)
    // OpenRFG (VOM) Fog.Bounce: how much the light the surfaces around send into the air lights the fog (what a ray from
    // the air meets: the game's colour there, its glow, the screens' pictures; 0 none, 1 as traced)
    double fog_bounce = 0.0;
    // OpenRFG (VOM) Fog.LightsSurfaces: how much the fog's light lights the surfaces around it (a sunlit shaft the floor
    // and the walls beside it); 0 none, 1 as traced
    double fog_lights_surfaces = 0.0;
    // OpenRFG (VOM) Fog.LightsHistory: the most frames the light of the emitters and the lights in the fog is averaged
    // over (fewer: a flash lights the fog while it lasts, the light follows a moving lamp; more: smoother); 0: as
    // Fog.History
    int fog_lights_history = 0;
    // OpenRFG (VOM) Fog.Lights: how much the lamps, the headlights, the fires and the flashes light the fog (the emitters
    // and the traced lights); 1 as traced, up to 10; 0 none
    double fog_lights = 1.0;

    // [Tonemap] the game's tone mapping while path tracing (the game's own renderer keeps its look): the bloom's strength
    // (1 the game's, 0 none: the glow it spreads around bright parts made a lit hole or window look like a lamp)
    double tonemap_bloom = 0.0;
    // how far the eye adapts to a scene darker than its time of day's base (Tonemap.EyeAdaptationDark: 1 all the way, as
    // eyes do; below 0 the game's amount, 0.3 to 0.5, which a path-traced room 10 to 30 times darker than the game's flat
    // fill left nearly black); brighter scenes keep the game's (patch/eye_adaption.h)
    double tonemap_eye_adaptation_dark = 1.0;
    // OpenRFG64: a filmic curve blended over the game's tone curve (patch/filmic.h): 0 the game's alone, 1 all filmic
    // (deeper shadows, brighter mid-tones, the same white); FilmicExposure scales what the curve is fed (1: the game's
    // y 0.3 kept)
    double tonemap_filmic = 0.5;
    double tonemap_filmic_exposure = 1.0;

    // [Particles] while path tracing, the particles the game draws over everything (always on top: the camera's wind
    // dust) drawn with the sky instead, behind every world object (render/sky_particles.h); false: the game's
    bool particles_always_on_top_with_sky = true;
    // the effects (the start of their names, comma separated) whose particles are drawn with the sky too: the wind's
    // gusts and dust devils (env_gust_a/b, env_gust_devil_a), which drift through walls; empty: none
    std::string particles_with_sky_effects = "env_gust,env_dust_camera";
    // Particles.Lights: in a game whose renderer pushes no emitters itself (rfg.exe, OpenRFG64; VOM's does), the glowing
    // particles and the coronas light the path tracer's rays and its fog, with shadows (render/particle_lights.h; with
    // GI.Emitters), and an effect lit that way keeps its own lights off; false: none. Particles.LightBrightness: their
    // light's scale (1: as bright as VOM's).
    bool particles_lights = true;
    double particles_light_brightness = 1.0;
    // Particles.NoLightEffects: the effects (parts of their names, comma separated) whose particles give none of that light:
    // the screens (the propaganda kiosks' env_news_kiosk_*, the EDF's computers' env_edf_screen_*, the machines'
    // *_screen_* and *_scrn_*), layers of large sprites whose picture is in their bitmaps, not in their colours (VOM's
    // renderer leaves them out too, the path tracer taking their pictures there, as the plugins do: GI.ScreenLight); empty:
    // none left out.
    std::string particles_no_light_effects = "news_kiosk,_screen_,_scrn_";

    // [Reflections] path-traced reflections in place of the lit shaders' specular ambient (with the core, Host.Mode=3)
    bool refl_enabled = false;
    double refl_length = 100.0;    // the rays' length in metres
    double refl_gloss = 32.0;      // the lobe's exponent around the mirror direction (higher: sharper)
    // OpenRFG64: each material's lobe exponent is its Specular_Power (0.1..128) times this, 8..1024; 0 every material
    // Reflections.Gloss (also the fallback: the terrain, what has no Specular_Power)
    double refl_gloss_scale = 1.0;
    bool refl_glass = true;        // the clear glass reflects (a mirror, Fresnel-weighted; with GI.Glass)
    double refl_glass_f0 = 0.2;    // its reflectance at normal incidence (Schlick's F0: plain glass 0.04, a mirror 1)
    double refl_glass_opacity = 0.8;  // its own lit colour's opacity, times the game's (1: the game's; less: clearer glass)
    int refl_history = 6;          // the most frames averaged
    int refl_filter_radius = 1;    // the spatial filter's radius in pixels
    double refl_blur_distance = 30.0;  // OpenRFG64: how far (m) a reflected thing is when it is blurred the most (0: none)

    // [Lights] shadows for the dynamic lights (render/lights.h), with the core (Host.Mode=3)
    bool lights_enabled = false;   // the visible point and spot lights get ray-traced shadow masks, at t15 for their passes
    int lights_max = 16;           // masks: the nearest lights get one, the others go unshadowed (no longer by the sun's)
    double lights_fixture = 0.3;   // metres around a light within which nothing shadows it (its lamp)
    // OpenRFG (VOM) Lights.PathTraced: the game's point and spot lights path traced (mirror/traced_lights.h), their light
    // passes not drawn (VOM's renderer hands them over; elsewhere render/lights.cpp's hook does); 0: drawn by the game,
    // shadowed by Lights.Enabled's masks
    bool lights_path_traced = false;
    // Lights.Headlights: with Lights.PathTraced in a game whose cars have no headlight light (rfg.exe, OpenRFG64), the
    // nearest this many cars with their headlights lit get a spot light each, as VOM's Dynamic Lights gives its cars at its
    // default level (render/headlights.h); 0 none. Lights.HeadlightBrightness: their colour's scale (VOM's 1.6).
    int lights_headlights = 4;
    double lights_headlight_brightness = 1.6;

    // [Test]
    bool auto_load_save = false;  // main menu -> Load Game -> most recent save, without input
    bool block_save_writes = false;
    bool god_mode = false;
    bool ignore_focus = false;    // the game keeps running when its window is not in front (no quick pause)
    // Test.HeadlightsAlways (Lights.Headlights): a shown car with its engine running counts as lit at any hour, so that a
    // test drive has one at once (a car made by day turns its headlights on at a random moment of the first night hour)
    bool test_headlights_always = false;
    int exit_after_main_menu_s = 0;
    int exit_after_gameplay_s = 0;
    int quit_after_gameplay_s = 0;  // the game's own quit at this gameplay second, as from its menu (its shutdown, its
                                    // window destroyed, exit(), the libraries unloaded; the Exit ones end the process)
    int exit_after_s = 0;         // watchdog: the session ends after this long whatever happens
    std::vector<double> shots_at; // screenshots at these gameplay seconds (shot_<s>.png in the session folder)
    double kill_host_at_s = 0;    // ends the host at this gameplay second (tests the fallback)
    int test_miss_every = 0;      // every Nth frame's core result left unused, as if missed (tests the misses)
    double test_fog_density = 1.0;  // Test.FogDensity: the volumetric fog's density over the game's fog's (tests: the
                                    // fog's structure seen in thick fog; the sky, the landmarks and see-through things
                                    // keep the game's)
    int probe_key = 0x2D;         // Test.ProbeKey: the key (virtual-key code; Insert) that logs what the rays under the
                                  // crosshair meet: what shadows that spot, what the rays see there (0: none)
    double probe_at_s = 0;        // Test.ProbeAt: one probe at this gameplay second (tests)
    int probe_at_frame = -1;      // Test.ProbeAtFrame: one probe at this gameplay frame (a replay's frame number)
    std::vector<double> probe_pixel;  // Test.ProbePixel: where the probe aims, fractions of the screen (x, y; default
                                      // its centre, the crosshair)
    std::string probes;           // Test.Probes: several probes, `frame@x,y/frame@x,y/...` (replay frames, fractions of the screen)
    std::vector<double> vanilla_at;  // Test.VanillaAt: Test.VanillaKey pressed at these gameplay seconds (tests)
    std::vector<double> glass_refl_at;  // Test.GlassReflectionsAt: the clear glass's reflections hidden, shown again, ...
                                        // at these gameplay seconds (A/B shots of one view)
    std::vector<double> vehicle_glass_at;  // Test.VehicleGlassAt: the vehicles' windows solid (as before they were
                                           // glass), glass again, ... at these gameplay seconds (A/B shots)
    int vanilla_key = 0x7A;       // Test.VanillaKey: the key (F11) that switches between the path tracing and the game's
                                  // own lighting and shadows, for comparing (the core keeps running; 0: none)
    std::wstring input_script;    // scripted mouse and keyboard input (test/input_script.h)
    int time_of_day = -1;         // the game clock set to this hour once gameplay starts, and held there (-1: the save's)
    std::string test_display_rows;  // Test.DisplayRows: at the main menu (before AutoLoadSave's load), the display menu opened,
                                    // its general page saved (display_rows.png in the run folder), then these rows chosen and
                                    // accepted: "renderer=0|1,dlss=0..5,fg=0|1" (any of them)
    std::string wrecking_crew;    // Test.WreckingCrew: main menu -> Wrecking Crew -> this map (its file name, as
                                  // wcdlc4, or its index; "current": the menu's) -> the match, instead of a save
    // FlyCamera (dev/fly_camera.h, from the PhysX project's): a key detaches the drawn view from the game camera and the
    // keyboard and mouse fly it, for screenshots. Off in the code (the game's own camera only), on in the release settings.
    bool fly_camera = false;          // FlyCamera.Enabled
    int fly_camera_key = 0x79;        // FlyCamera.Key: its switch (a virtual-key code; F10)
    int fly_camera_speed = 10;        // FlyCamera.Speed: metres per second
    int fly_camera_look_speed = 100;  // FlyCamera.LookSpeed: mouse and arrow-key turning, percent
    bool fly_camera_hide_hud = true;  // FlyCamera.HideHud: the HUD hidden while flying
    bool test_fly_camera = false;     // Test.FlyCamera: one scripted flight 15 s into gameplay, its checks logged, with
                                      // pictures fly_*.png in the run folder
    // Screenshot (dev/screenshot_key.h): a key that saves the frame on screen, at full size, as a PNG. Off in the code,
    // F12 in the release settings.
    int screenshot_key = 0;                       // Screenshot.Key (a virtual-key code; 0: none)
    std::wstring screenshot_folder;               // Screenshot.Folder (empty: "screenshots" next to the game's program)
    std::vector<double> test_screenshot_key_at;   // Test.ScreenshotKeyAt: as if the key were pressed at these gameplay
                                                  // seconds (into the run folder's screenshots\ unless a folder is set)
};

Config load_config(const std::wstring& ini_path);
std::string describe(const Config& c);
