#include "mirror/traced_lights.h"

#include <windows.h>

#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <vector>

#include "core/log.h"
#include "core/session.h"
#include "frame_scene.h"
#include "hooks/binding.h"

namespace traced_lights {

namespace {

std::atomic<bool> g_enabled{false};
std::mutex g_mutex;
std::vector<rfgrt_scene_light> g_drawn;  // handed over since the last collect
std::vector<rfgrt_scene_light> g_frame;  // the frame's, for its scene's worker

uint64_t g_frames = 0, g_frames_with = 0, g_written = 0, g_dropped = 0, g_spots = 0, g_most = 0, g_bad = 0, g_near = 0;
// the hand-overs a frame (render_lighting_passes' calls): since the last collect, and over the run
uint32_t g_calls = 0, g_calls_with = 0;
uint64_t g_frames_called = 0, g_frames_multi = 0, g_frames_multi_with = 0, g_calls_most = 0;

// The camera as the GPU sees it (render-offset space): rl_camera's view matrix (row-vector, p_view = p V + t), whose
// columns are its axes and where p V + t = 0 is its position (as the core takes it: rtcore.cpp); camera_to_world's
// translation is not that position (metres off, the camera's boom).
void camera_of(const rfgrt_frame::SlotHeader* h, float origin[3], float right[3], float up[3], float forward[3]) {
    const float* V = h->camera.view;
    for (int j = 0; j < 3; ++j) {
        right[j] = V[j * 4 + 0];
        up[j] = V[j * 4 + 1];
        forward[j] = V[j * 4 + 2];
        origin[j] = -(V[12] * V[j * 4 + 0] + V[13] * V[j * 4 + 1] + V[14] * V[j * 4 + 2]);
    }
}

// Test.Flashlight (RFGRT_TEST_FLASHLIGHT, its brightness; 0 none): a spot light carried with the camera, a little to its
// right and below, where it looks, among the traced lights: the path tracer's lights to be seen in any recording.
float flashlight() {
    static const float b = [] {
        char v[16] = {};
        const DWORD n = GetEnvironmentVariableA("RFGRT_TEST_FLASHLIGHT", v, sizeof(v));
        const float f = n > 0 && n < sizeof(v) ? float(atof(v)) : 0.0f;
        return std::isfinite(f) && f > 0.0f ? (f < 100.0f ? f : 100.0f) : 0.0f;
    }();
    return b;
}

}  // namespace

void set_enabled(bool on) { g_enabled = on; }
bool enabled() { return g_enabled.load(); }

void add(const rfgrt_scene_light* lights, uint32_t count) {
    if (!g_enabled.load()) return;
    std::lock_guard<std::mutex> lock(g_mutex);
    ++g_calls;
    // an empty list leaves the frame's (another scene's lighting passes, with none, do not take the frame's lights away);
    // a list replaces it (the frame's last)
    if (!lights || !count) return;
    ++g_calls_with;
    g_drawn.assign(lights, lights + count);
}

void collect() {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_frame.swap(g_drawn);
    g_drawn.clear();
    if (g_calls) {
        ++g_frames_called;
        g_frames_multi += g_calls > 1 ? 1 : 0;
        g_frames_multi_with += g_calls_with > 1 ? 1 : 0;
        g_calls_most = g_calls > g_calls_most ? g_calls : g_calls_most;
    }
    g_calls = g_calls_with = 0;
}

void write(rfgrt_frame::SlotHeader* h) {
    h->traced_light_count = 0;
    h->traced_lights_dropped = 0;
    h->pad9[0] = h->pad9[1] = 0;
    if (!g_enabled.load()) return;
    std::lock_guard<std::mutex> lock(g_mutex);
    uint32_t n = 0, dropped = 0;
    for (const rfgrt_scene_light& l : g_frame) {
        bool ok = (l.type == 1 || l.type == 2) && std::isfinite(l.range) && l.range > 0.05f && l.range < 5000.0f;
        for (int k = 0; k < 3; ++k) ok = ok && std::isfinite(l.position[k]) && std::isfinite(l.color[k]) && l.color[k] >= 0.0f;
        if (!ok || !(l.color[0] + l.color[1] + l.color[2] > 0.0f)) {
            ++g_bad;
            continue;
        }
        if (n >= rfgrt_frame::kMaxTracedLights) {
            ++dropped;
            continue;
        }
        rfgrt_frame::TracedLight& e = h->traced_lights[n++];
        for (int k = 0; k < 3; ++k) {
            e.position[k] = l.position[k] - h->render_offset[k];
            e.color[k] = l.color[k];
            e.direction[k] = l.type == 2 ? l.direction[k] : 0.0f;
        }
        e.range = l.range;
        e.range_start = l.range_start < l.range ? (l.range_start > 0.0f ? l.range_start : 0.0f) : 0.0f;
        e.cos_hotspot = l.type == 2 ? l.cos_hotspot : -2.0f;
        e.cos_falloff = l.type == 2 ? l.cos_falloff : -2.0f;
        e.source_radius = l.source_radius > 0.01f ? l.source_radius : 0.01f;
        e.fixture = l.fixture > 0.0f ? l.fixture : 0.0f;
        e.type = l.type;
        g_spots += l.type == 2 ? 1 : 0;
    }
    float cam[3], right[3], up[3], forward[3];
    camera_of(h, cam, right, up, forward);
    if (flashlight() > 0.0f && n < rfgrt_frame::kMaxTracedLights) {  // Test.Flashlight
        rfgrt_frame::TracedLight& e = h->traced_lights[n++];
        const float b = flashlight();
        for (int k = 0; k < 3; ++k) {
            e.position[k] = cam[k] + right[k] * 0.4f - up[k] * 0.3f;
            e.direction[k] = forward[k];
        }
        e.color[0] = b;
        e.color[1] = b * 0.95f;
        e.color[2] = b * 0.85f;
        e.range = 40.0f;
        e.range_start = 2.0f;
        e.cos_hotspot = 0.978f;  // 12 degrees
        e.cos_falloff = 0.927f;  // 22 degrees
        e.source_radius = 0.05f;
        e.fixture = 0.0f;
        e.type = 2;
    }
    h->traced_light_count = n;
    h->traced_lights_dropped = dropped;
    // the nearest light to the camera: where one comes within 20 m, logged (a frame every 30 s at most), and counted
    if (n) {
        const float cx = cam[0], cy = cam[1], cz = cam[2];
        float nearest = INFINITY;
        uint32_t which = 0;
        for (uint32_t i = 0; i < n; ++i) {
            const rfgrt_frame::TracedLight& e = h->traced_lights[i];
            const float dx = e.position[0] - cx, dy = e.position[1] - cy, dz = e.position[2] - cz;
            const float d = std::sqrt(dx * dx + dy * dy + dz * dz);
            if (d < nearest) {
                nearest = d;
                which = i;
            }
        }
        g_near += nearest < 20.0f ? 1 : 0;
        static int64_t s_last = -1000;
        const int64_t frame = session::gameplay_frames();
        if (nearest < 20.0f && frame - s_last >= 1800) {
            s_last = frame;
            const rfgrt_frame::TracedLight& e = h->traced_lights[which];
            LOG("lights (Lights.PathTraced): gameplay frame %lld: a light %.1f m from the camera (type %u, range %.1f, colour "
                "%.2f %.2f %.2f, direction %.2f %.2f %.2f)",
                static_cast<long long>(frame), nearest, e.type, e.range, e.color[0], e.color[1], e.color[2], e.direction[0],
                e.direction[1], e.direction[2]);
        }
    }
    // a sample now and then: the lights as the core gets them (render-offset space)
    static uint64_t s_logged = 0;
    if (n && (s_logged++ % 1800) == 0) {
        const float cx = cam[0], cy = cam[1], cz = cam[2];
        for (uint32_t i = 0; i < n && i < 4; ++i) {
            const rfgrt_frame::TracedLight& e = h->traced_lights[i];
            const float dx = e.position[0] - cx, dy = e.position[1] - cy, dz = e.position[2] - cz;
            LOG("lights (Lights.PathTraced): %u this frame; %u: type %u at (%.1f %.1f %.1f), %.1f m from the camera at "
                "(%.1f %.1f %.1f), colour (%.3f %.3f %.3f), range %.1f from %.1f, direction (%.2f %.2f %.2f), cos hot spot "
                "%.3f falloff %.3f, source %.2f m, fixture %.2f m",
                n, i, e.type, e.position[0], e.position[1], e.position[2], std::sqrt(dx * dx + dy * dy + dz * dz), cx, cy, cz,
                e.color[0], e.color[1], e.color[2], e.range, e.range_start, e.direction[0], e.direction[1], e.direction[2],
                e.cos_hotspot, e.cos_falloff, e.source_radius, e.fixture);
        }
    }
    ++g_frames;
    g_frames_with += n ? 1 : 0;
    g_written += n;
    g_dropped += dropped;
    g_most = n > g_most ? n : g_most;
}

void log_stats() {
    if (!g_enabled.load()) return;
    std::lock_guard<std::mutex> lock(g_mutex);
    LOG("lights (Lights.PathTraced): the game's point and spot lights path traced in %llu of %llu frame scenes, %.1f a frame "
        "(%llu at most; spots %llu), their light passes not drawn; left out: past the slot's %u %llu, unreadable %llu",
        static_cast<unsigned long long>(g_frames_with), static_cast<unsigned long long>(g_frames),
        g_frames ? double(g_written) / double(g_frames) : 0.0, static_cast<unsigned long long>(g_most),
        static_cast<unsigned long long>(g_spots), rfgrt_frame::kMaxTracedLights, static_cast<unsigned long long>(g_dropped),
        static_cast<unsigned long long>(g_bad));
    LOG("lights (Lights.PathTraced): a light within 20 m of the camera in %llu frame scenes", static_cast<unsigned long long>(g_near));
    LOG("lights (Lights.PathTraced): handed over in %llu frames, more than once in %llu (%llu of them with lights more than "
        "once: the last list taken), %llu at most",
        static_cast<unsigned long long>(g_frames_called), static_cast<unsigned long long>(g_frames_multi),
        static_cast<unsigned long long>(g_frames_multi_with), static_cast<unsigned long long>(g_calls_most));
}

}  // namespace traced_lights
