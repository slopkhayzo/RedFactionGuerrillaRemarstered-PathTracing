#pragma once
#include <cstdint>

struct Config;
struct ID3D11DeviceContext;
struct ID3D11RenderTargetView;
struct ID3D11ShaderResourceView;

// The frame seam (research/docs/01 section 3): rl_scene_renderer::render, on the render thread, records the depth
// pre-pass, the occlusion queries and the shadow cascades with their projection into ClbTexture straight onto the
// immediate context, then finishes the scene thread's command list (keen::graphics::endCommandBuffer, called only
// there) and executes it: SSAO, the base pass that samples ClbTexture, everything after. Right after
// endCommandBuffer the depth and ClbTexture of this frame are complete on the immediate context and nothing has read
// ClbTexture yet: that is where ray-traced results go in.
namespace seam {

bool install(const Config& cfg);
// Stops the ray tracing core (session flush handler).
void shutdown(bool at_exit);
// Path tracing switched off (core/active.h), before the core stops: what this frame seam keeps of the core's frames
// (fence values, its last result, the shadow and occlusion skips) goes back to its start, for the next core.
void on_core_stop();
// The frame number of the render() under way, for the scene thread that records the same frame's passes (its
// command list ends at the seam): 0 before frames are exchanged with the core.
int64_t frame_rendering();
// The main scene's rl_scene_renderer, once a seam has seen it (null before). The scene thread records its passes with
// an rl_renderer of its own, not the one render() is given: the scene renderer is what tells the main scene's passes.
uint8_t* main_scene_renderer();
// OpenRFG64 timing: the game's Present (render thread): the GPU split of the frame it ends (seam.cpp GpuClock)
void gpu_frame_end();
// The core's volumetric fog (rgb what it scatters toward the camera, a what of the surface's light gets through; a 0
// where the fog is not the core's) blended over the lit scene in `target` (w x h): the scene's colour times a plus rgb.
// Recorded on `ctx` (the scene thread's), its state put back after.
void composite_fog(ID3D11DeviceContext* ctx, ID3D11RenderTargetView* target, uint32_t w, uint32_t h, ID3D11ShaderResourceView* fog);
// OpenRFG64: what the clear glass in front of each pixel does to its colour (GI.GlassTint: the core's view_tint, rgb, 1
// without glass) multiplied into the lit scene in `target` (w x h), before the glass is drawn over it. As composite_fog.
// False when nothing was drawn.
bool composite_tint(ID3D11DeviceContext* ctx, ID3D11RenderTargetView* target, uint32_t w, uint32_t h, ID3D11ShaderResourceView* tint);

}  // namespace seam
