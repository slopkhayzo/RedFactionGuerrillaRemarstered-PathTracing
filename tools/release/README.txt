rfgrt @VERSION@ - path tracing for Red Faction Guerrilla Re-Mars-tered
=====================================================================

What it does
------------
The game's lighting is path traced on the graphics card, the way Cyberpunk 2077's RT Overdrive does it: the game draws
its world, materials and effects as it always has, and the light falling on them is traced through the scene.

- Global illumination: the light bounced off everything around a surface, in place of the game's flat ambient
  colour. Shaded walls take on the colour of the sunlit ground in front of them; rooms, alleys and the undersides of
  things darken where the sky cannot reach; and what is lit, the game's lights and glowing materials included, lights
  its surroundings, also once it is out of view (the light of what was seen is kept in the world for half a minute)
  and bounce after bounce.
- Light from the sky comes in through doors and windows in the colour of the sky the game draws, and goes through
  glass and every other see-through material. Windows and glass shards are lit by it too: they take soft shadows
  and the light around them instead of the game's flat lighting. The patterned glass of the multiplayer maps scatters
  the light through it, as frosted glass does: no sunlight passes straight through, the panes glow on the other side
  with the light falling on them, tinted by their colour ([GI] FrostedGlass). Sunlight through the clear windows takes
  the colour of the glass where it passes it, pane by pane and texel by texel, and so does the light bounced in
  through them ([GI] WindowTint).
- Windows reflect: clear glass mirrors the path-traced scene and the sky, some of it straight on and more and more at
  grazing angles, as glass does ([Reflections] GlassReflectance: 0.04 is plain glass, 1 a mirror; 0.2 by default).
- What the rays hit out of view has its own textures and colours: reflections in windows show the buildings, rubble
  and props as they look, and the light they bounce takes their colour ([GI] Textures). The terrain, drawn by a shader
  of its own, shows in reflections as the game last drew it, or in its soil's dark rust where it was not seen
  ([GI] TerrainAlbedo).
- No sun glints in the shade: the game's materials keep a little of the sun's highlight in full shadow, which showed
  as bright edges inside buildings and vehicles once their shade was path-traced ([Shadows] Specular). The patterned
  glass of the multiplayer maps no longer glows in the shade either, and the terrain no longer reflects the open sky
  in caves and under buildings.
- Shadows for every light. The sun's are ray traced instead of drawn from the game's shadow maps: soft, with edges that
  widen with distance from what casts them, sharp where objects touch the ground, and none of the shadow maps' limits
  (no blocky or shimmering edges, no shadows fading out at a distance).
- The game's lights are path traced: explosions, fires, flares, the lamps placed in the levels and the arc welder's arc
  light the scene with soft shadows, their light bouncing on, in place of the game's own light passes, in which most
  of them shone through walls ([Lights] PathTraced).
- Cars light the road: the game draws headlights as glows only, so the nearest cars with their headlights on get a
  spot light each, path traced, the beams showing in the fog ([Lights] Headlights).
- Glowing effects give light: fires, welds, muzzle flashes and the lamps' coronas light what is around them and the
  fog ([GI] Emitters, [Particles] Lights). Monitors and screens light the room in the colours of the picture
  they show ([GI] ScreenLight).
- Volumetric fog: the game's fog, in its colour and density, lit by what reaches it. The sun breaking through makes
  light shafts, the fog in shadows and indoors is darker, and fog both the sun and the sky reach looks as the game's.
  Lamps, headlights, explosions and glowing effects light it too, and so do the lit walls and floors around it
  ([Fog]). Glass is fogged at its own depth; the sky and the distant landmarks are hazed as the game hazes the far
  terrain ([Fog] SkyHaze); particles and effects keep the game's own fog.
- Reflections: the materials that reflect their surroundings in the game (most buildings, the destructible ones too,
  and the terrain) reflect the path-traced scene instead of a plain sky. As in the game, they show mostly at grazing
  angles.
- Everything the game draws takes part: buildings and every piece Geo-Mod breaks them into, rubble, props, vehicles,
  the terrain, and characters in their animated poses.
- The game's moving cloud shadows stay, on top of the ray-traced ones, and shade the bounced sunlight, the fog and the
  light through glass too ([GI] CloudShadows).
- A tone mapping of its own for the path-traced picture: no bloom over it, the eye adapting to dark scenes, a filmic
  curve ([Tonemap]).
- On NVIDIA RTX graphics cards the bounced light is denoised by NVIDIA DLSS Ray Reconstruction; elsewhere by the
  mod's own filter ([GI] Denoiser). With Ray Reconstruction the bounced light can also be traced at part of the
  picture's resolution, Ray Reconstruction filling in the rest, faster: DLAA (all of it, the default), or the DLSS
  quality, balanced, performance and ultra performance modes ([DLSS] Mode).
- DLSS Frame Generation on NVIDIA GeForce RTX 40 and 50 series cards: a generated frame between each two, about twice
  the frames shown ([FrameGeneration], off as it ships). The frames are presented by rfgrt_present.exe, 64-bit as
  NVIDIA Streamline is, over the game's window.
- The display menu's general page gets three rows: RENDERER (PATH TRACED or STANDARD, taken at the game's next start),
  DLSS and FRAME GENERATION. They change from the main menu ([Menu]).
- A free camera and a screenshot key, for pictures without the HUD (see Keys).
- The game no longer renders its shadow maps or its screen-space ambient occlusion. The path tracing costs about 12 ms
  of graphics card time a frame at 1920x1080 on an RTX 4090 with Ray Reconstruction at DLAA (10 to 15 ms over a long
  campaign session), less in the DLSS modes that trace part of the picture. Every frame waits for its own path
  tracing ([Host] WaitMs): where it takes most of the graphics card's time, the game runs at its pace rather than show
  a frame with the lighting of the one before.
- The ray tracing runs in a separate 64-bit process, so the 32-bit game keeps its memory.
- The mod also runs in OpenRFG64, the game rebuilt as a 64-bit program, as a 64-bit plugin (the ray tracing then in
  the game's own process); that build comes with OpenRFG64's packages.

Requirements
------------
- Red Faction Guerrilla Re-Mars-tered, GOG or Steam version. The mod checks the game executable and stays inactive
  with any other build.
- 64-bit Windows 10 (version 2004 or newer) or 11.
- A graphics card with DirectX ray tracing (DXR 1.1): NVIDIA RTX 20 series or newer, AMD Radeon RX 6000 series or
  newer, Intel Arc. Without one the game runs as it ships. DLSS Ray Reconstruction needs an NVIDIA RTX card, DLSS
  Frame Generation an NVIDIA GeForce RTX 40 or 50 series card.
- With rfgphys (the PhysX mod): version 0.5.0 or newer. Older versions take 128 MB more of the game's memory (see
  Known limitations), and with the Steam version the game then crashed already in the main menu in testing.

Install
-------
The mod comes in two archives:
    rfgrt-@VERSION@-with-asi-loader.zip   everything, including Ultimate ASI Loader 9.7.4 (as dinput8.dll)
    rfgrt-@VERSION@-plugin-only.zip       the same without the loader, for a game that already has one
The mod needs Ultimate ASI Loader, any version from 2018 on, loading .asi files from the scripts folder.

If the game folder already has a dinput8.dll, do not overwrite it: Sledge, the game's mod manager, uses that name
too. Use the plugin-only archive then, with Ultimate ASI Loader installed under another of its names (winmm.dll, for
one), unless another mod already put it there that way.

Extract the archive into the game folder, the one that contains rfg.exe, and let it merge the folders. In Steam:
right-click the game, Manage, Browse local files; in GOG Galaxy: the game's settings, Manage installation, Show
folder.
It adds:
    dinput8.dll                      Ultimate ASI Loader 9.7.4 (only in the archive with the loader)
    scripts\rfgrt.asi                the mod
    scripts\rfgrt.ini                its settings
    scripts\rfgrt\rfgrt_host.exe     the ray tracing process; keep it next to rfgrt.asi
    scripts\rfgrt\nvngx_dlssd.dll    NVIDIA DLSS Ray Reconstruction, used on NVIDIA RTX graphics cards
    scripts\rfgrt\rfgrt_present.exe  presents the frames for DLSS Frame Generation, with NVIDIA Streamline (sl.*.dll)
                                     and DLSS Frame Generation (nvngx_dlssg.dll) beside it
    CrashDumps\                      crash reports (see below)

Keys
----
    F10      free camera, for screenshots (single player): W/S/A/D move along the view, Space/Ctrl up and down, Q/E
             roll, the mouse or the arrow keys turn, Shift moves faster, Alt slower, the mouse wheel zooms and the
             middle mouse button resets the zoom. Meanwhile the player stands still and the HUD is hidden; F10 again
             gives the view back as it was ([FlyCamera]).
    F12      screenshot: the game as it is on screen, at full size, as a PNG in a screenshots folder next to rfg.exe
             ([Screenshot]).
    F11      switches between the path tracing and the game's own lighting and shadows, on the spot, to compare
             ([Test] VanillaKey).
    Insert   names what the rays meet under the crosshair, in the session's log (see Logs and crash reports;
             [Test] ProbeKey).
Each can be given another key or turned off in rfgrt.ini. rfgphys (the PhysX mod) has the same free camera, off in its
settings as it ships: keep only one of them on.

Settings
--------
scripts\rfgrt.ini, explained in the file. Enabled=0 turns the mod off without uninstalling it. Each effect has a
section of its own and can be turned off there. [GI] Sky scales the sky's light (0 leaves only the sun, the lights and
glowing surfaces, bounced around), [GI] Bounce the bounced light, [GI] SkyDrawn the sky's light (1 the colour of the
sky as drawn at the brightness the game gives its shade, 2 the drawn sky as it is, about four times darker, 0 the
game's ambient colour), [GI] Denoiser the denoiser of the bounced light (2 NVIDIA DLSS Ray Reconstruction, 1 the
mod's own filter, faster). The display menu's RENDERER, DLSS and FRAME GENERATION rows set [Host] Enabled, [DLSS] Mode
and [FrameGeneration] Enabled, from the main menu (greyed out in a game).

Uninstall
---------
Delete scripts\rfgrt.asi, scripts\rfgrt.ini, scripts\rfgrt\, scripts\rfgrt_runs\ and CrashDumps\, and dinput8.dll
unless another mod uses it. The screenshots folder holds your pictures. The mod writes nothing into your saves.

Logs and crash reports
----------------------
Every game session writes scripts\rfgrt_runs\<date-time>-session\rfgrt.log and rfgrt_host.log; the newest 10
sessions are kept. While the CrashDumps folder exists, Ultimate ASI Loader writes a crash dump there (about 60 MB
each) if the game crashes; delete the folder to turn that off. When reporting a problem, include the session folder
and, after a crash, the files from CrashDumps.

A shadow that should not be there, or one that is missing: put the crosshair on the spot and press Insert. The
session's rfgrt_host.log then names what the ray tracing meets there: the object that shadows that spot, and whether it
sees what the game drew there (the key is [Test] ProbeKey in rfgrt.ini). F11 switches between the path tracing and the
game's own lighting and shadows on the spot, to compare ([Test] VanillaKey).

Known limitations
-----------------
- The bounced light takes the colours the game showed. A surface not seen yet lights its surroundings as a plain grey
  surface would, under the sun, the sky it sees and one more bounce; a light or a glow not seen yet adds none.
- The sky's colour is learnt from the parts of it on screen: until some of it has been seen, the game's own ambient
  colour stands in ([GI] SkyDrawn=0 keeps that colour).
- The game is 32-bit: it and every mod in it share 4 GB of address space. With rfgphys (the PhysX mod, which takes
  about 430 MB of it with its default settings; the Steam version itself takes about 40 MB more than the GOG version)
  a long Wrecking Crew match full of destruction can use it up; the game then stops with a fatal error (possibly
  hidden behind its window). Objects flickering in and out are the sign that it is nearly used up: restart the game
  then. This mod logs what is left every minute.
- Metals and the EDF's vehicles have no reflections in the game's materials, and get none.
- The game adapts its exposure to the frame's brightness. With the bounced light in, the sunlit parts of daylight
  scenes come out a little darker than in the original ([GI] Bounce lowers it).
- Up to 16 dynamic lights at a time get shadows, the nearest first.
- The ray tracing holds up to 65,536 objects. A Wrecking Crew map levelled with rfgphys keeping all its debris can
  have more: the farthest then cast no shadow and get no bounced light from the ray tracing.
- With the sun low, the terrain's ledges and ridges cast sharp shadows on the slopes below them, as dark bands (F11
  compares with the game's own shadows on the spot).
- Surfaces the game cuts out with a texture (chain-link fences, gratings, foliage) cast solid shadows.
- Some meshes are not ray traced yet and cast no shadow: the game's clone meshes (much of the vegetation and some
  props), the low-detail far terrain and landmarks, particles and decals.
- If the ray tracing process stops, the game goes back to its own lighting and shadows for the rest of the session.
- DLSS Frame Generation works in a window or borderless (in exclusive full screen the game presents its own frames,
  without it), and generates while the game's window is in front. RivaTuner's on-screen display slows it down a lot:
  set RivaTuner's detection level to None for the game.

License
-------
rfgrt is released under the MIT License (rfgrt_licenses\rfgrt-MIT.txt).

Third-party components
----------------------
- Ultimate ASI Loader (https://github.com/ThirteenAG/Ultimate-ASI-Loader), MIT License (in the archive with the
  loader)
- MinHook (https://github.com/TsudaKageyu/minhook), BSD 2-Clause License
- NVIDIA DLSS Ray Reconstruction (nvngx_dlssd.dll, from https://github.com/NVIDIA/DLSS), NVIDIA RTX SDKs License.
- NVIDIA Streamline (sl.*.dll, from https://github.com/NVIDIA-RTX/Streamline), MIT License, with DLSS Frame Generation
  (nvngx_dlssg.dll), NVIDIA RTX SDKs License, and NVIDIA Reflex (sl.reflex.dll), NVIDIA's SDK license agreement.
  NVIDIA, RTX, DLSS and Reflex are trademarks of NVIDIA Corporation.
The license texts are in rfgrt_licenses\.

Misc
----
For more game fixes, visit: https://slop-blog.enkhayzomachines.net/fixes :)
