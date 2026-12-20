#pragma once
// The materials for the rays' hits (world-space shading): what a material map entry draws, as the core's shaders read it
// (scene_ring.h MaterialEntry: its diffuse map, tiling, colour, self-illumination), and the diffuse maps themselves: a
// game texture is copied, its mips from 256 texels down, into a texture shared with the core, which keeps it in its
// bindless table at the id given here (scene_ring.h kTextureAdd). Reflections and the GI's hits off screen then show the
// surface's own colour instead of a plain grey (mirror/instances.cpp sends each mesh's materials, kMeshMaterials).
#include <cstdint>
#include <string>

#include "scene_ring.h"

struct ID3D11Device;
struct ID3D11DeviceContext;

namespace textures {

constexpr uint32_t kNone = rfgrt_scene::kNoTexture;
enum State : uint8_t { kUnknown = 0, kPending = 1, kSent = 2, kFailed = 3 };

// The textures sent at all (GI.Textures, with the core's GI or reflections); off: materials name none.
void set_enabled(bool on);
bool enabled();
// OpenRFG64: the light the emitters' materials give the rays (GI.Emissive: rfg-lightsource; GI.Glow: the rfg-vfx-glow
// halos), in the game's units; 0 leaves them plain materials. Before the first material is read.
void set_emission(double emissive, double glow, double self_lit, double effect_glow);
// OpenRFG64 Reflections.GlossScale: each material's reflections' lobe exponent its Specular_Power times this (0: off)
void set_gloss(double scale);
// OpenRFG64: the screens' texture names (GI.Screens: pieces of names, comma-separated, any case); before the first scene
void set_screens(const std::string& names);
// The core's id for a game texture handle (rl_texture_desc's): the texture is copied and sent at a later seam. kNone
// for no texture, textures off, or past the table's end. Any thread.
uint32_t id_of(uint32_t handle);
// The same for a game texture known by its device object (keen::TextureData*, as rl_shadow_system::m_pCloudTexture holds
// the cloud shadows' texture) rather than its handle; and that texture's full size (false until it has a view). Any
// thread.
uint32_t id_of_data(const void* texture_data);
bool data_size(const void* texture_data, uint32_t* width, uint32_t* height);
// A bitmap's animation strip (a game texture handle, as a particle material names it): its frames' columns and rows, as
// rl_particle_renderer::set_texture reads them from its peg (an animation strip's tiles; 1 x 1 for any other bitmap).
// False, with 1 x 1, for a bitmap that cannot be read (a dynamic one, none, or a build without bm_get_entry). Any thread.
bool strip_tiles(int handle, uint32_t* columns, uint32_t* rows);
// Where a texture id stands: kSent once the core has it (a material naming it may follow), kFailed for one that will never
// come (kNone included). Any thread.
State state(uint32_t id);
// A material (its handle in a material map's entries): its diffuse map (id_of), the constants the game's shaders take with
// it. False when it cannot be read (out: no texture, the defaults). Any thread the snapshot runs on.
bool material_entry(uint32_t material_handle, rfgrt_scene::MaterialEntry* out);
// OpenRFG64: a terrain material's baked colour map (the subzone's "...comb" texture, 512 texels over its 256 m height
// mesh, which the game draws far terrain with): the core's id (id_of), kNone if the material has none. Any thread the
// snapshot runs on.
uint32_t terrain_colour(uint32_t material_handle);
// OpenRFG64: a resolved material's rl_material_data (rl_material::m_data), nullptr when it has none or the field is not a
// pointer yet (seen: 0x20000, a material still loading). Reading through such a value faulted every run: caught, but each
// fault took one of the crash log's 4 reports, which a real crash later would then not get. Faults if `m` is unreadable.
const uint8_t* material_data(const uint8_t* m);
// The field holds something other than null that is not a pointer (see material_data).
bool material_data_unset(const uint8_t* m);
// Render thread, at the seam, before fence A's signal for `frame`: sends the copies whose frame the core has queued
// (`core_queued`: a frame it queues after reading the record waits on a later fence value, after the copy), then copies a
// few of the textures asked for since (their device objects are the game's: read there), sent at a later seam.
void on_seam(ID3D11Device* dev, ID3D11DeviceContext* ctx, int64_t frame, int64_t core_queued);
void log_stats();
// OpenRFG64 probe (the terrain's and roads' textures for the rays, not made yet): a material's shader, its textures by
// stage (handle, file name, size, format) and its first constant rows, read from its rl_material_data as stored (the
// same layout on x86 and x64: et_ptr_offsets). `what` names it in the log. Any thread the snapshot runs on.
void log_material_layout(const char* what, uint32_t material_handle);
// Path tracing switched off (core/active.h): the core's texture table is gone; the next core's starts empty, and the
// textures are asked for again as the materials name them.
void on_core_stop();

}  // namespace textures
