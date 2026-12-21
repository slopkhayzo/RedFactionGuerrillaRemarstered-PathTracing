#include "render/headlights.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <mutex>

#include "core/active.h"
#include "core/config.h"
#include "core/log.h"
#include "core/session.h"
#include "game/rfg.h"
#include "hooks/binding.h"
#include "hooks/hooks.h"

namespace headlights {
namespace {

// Magic numbers: VOM's headlight spots (vehicle_effects.cpp): a warm white, 32 m reach (full within 2 m), a 17 degree hot
// spot inside a 32 degree cone (half angles, radians), 30 cm ahead of the lamps; and a 10 cm source, as VOM hands its
// lights to the path tracer.
constexpr float kRange = 32.0f;
constexpr float kRangeStart = 2.0f;
constexpr float kHotspot = 0.30f;
constexpr float kFalloff = 0.56f;
constexpr float kAhead = 0.3f;
constexpr float kColor[3] = {1.0f, 0.93f, 0.78f};
constexpr float kSourceRadius = 0.1f;
// Magic numbers: VOM's Dynamic Lights at its default level (medium) draws a light up to 80 m past its reach from the
// camera, the last quarter of that fading out (rl_dynamic_lights_fade).
constexpr float kFadeDistance = 80.0f;
// The game's own values: a headlight's type (vehicle_light_type VLT_HEAD_LIGHT), a detached component's flag
// (VCF_DETACHED), and a light's tag as vehicle_light::start_coronas names it (0x05 in the high byte, then the light's index,
// then its first tag).
constexpr int kHeadLight = 0;
constexpr uint32_t kDetached = 0x20000;
constexpr uint32_t kLightTag = 0x500;
// More light records than a car has (20 in rfg.exe): not a car's.
constexpr uint32_t kMaxLamps = 64;
// Lit cars kept at once.
constexpr uint32_t kMaxCars = 64;
// A car's spot lasts this many gameplay frames past its last update: the game updates every car's lights each frame, so a
// car not updated any more is gone (destroyed, despawned, streamed out).
constexpr int64_t kStaleFrames = 4;

struct Spot {
    const void* car;
    int64_t frame;  // the gameplay frame of its last update
    float position[3];
    float direction[3];
};

bool g_on = false;
uint32_t g_cars = 4;
float g_brightness = 1.6f;
float g_fixture = 0.3f;
// Test.HeadlightsAlways: a shown car with its engine running counts as lit at any hour, so that a test drive has one
// without waiting for the game to turn its headlights on (a car made by day turns them on at a random moment of the game's
// first hour of night: 75 s on average).
bool g_test_always = false;

std::mutex g_mutex;
Spot g_spots[kMaxCars];
uint32_t g_count = 0;
uint64_t g_updates = 0, g_lit = 0, g_no_lamp = 0, g_unreadable = 0, g_full = 0, g_aged = 0, g_cleared = 0;
uint64_t g_collects = 0, g_collects_with = 0, g_handed = 0, g_most = 0, g_faded = 0;
uint32_t g_lamps_most = 0;

using GetTagWorldCoords = bool(__thiscall*)(void*, int, float*, float*, float*, float*);

// The car's spot (world space), as VOM's vehicle_headlight_spot_update makes it: 1 when its headlights are lit and one of
// them is left (unbroken, its part attached), 2 when they are lit but none is left, 0 when they are not lit, -1 when the
// car cannot be read. `lamps`: the headlights counted.
int read_spot(uint8_t* car, float position[3], float direction[3], uint32_t* lamps) {
    __try {
        if (!rfg::field<uint8_t>(car, rfg::off::Vehicle_rdd + rfg::off::VehicleRdd_loaded)) return 0;
        // lit as the game lights its headlights' coronas: shown (the flag rfg.pdb names _dont_use_me, which the game tests
        // there), its engine running and its headlights on
        if (!rfg::bit(car, rfg::off::Object_flags, rfg::off::ObjectFlags_dontUseMe) ||
            !rfg::bit(car, rfg::off::Vehicle_flags, rfg::off::VehicleFlags_engineRunning))
            return 0;
        if (!g_test_always && !rfg::bit(car, rfg::off::Vehicle_flags, rfg::off::VehicleFlags_headlightsOn)) return 0;
        uint8_t* data = car + rfg::off::Vehicle_rdd + rfg::off::VehicleRdd_data;
        const uint32_t n = rfg::field<uint32_t>(data, rfg::off::VehicleData_numLights);
        const uint32_t components = rfg::field<uint32_t>(data, rfg::off::VehicleData_numComponents);
        if (n > kMaxLamps) return -1;
        const GetTagWorldCoords get_tag = rfg::fn<GetTagWorldCoords>(rfg::rva::vehicle__get_tag_world_coords);
        float sum[3] = {0.0f, 0.0f, 0.0f}, forward[3] = {0.0f, 0.0f, 0.0f};
        uint32_t count = 0;
        for (uint32_t i = 0; i < n; ++i) {
            uint8_t* light = data + rfg::off::VehicleData_lights + i * rfg::off::VehicleLight_size;
            if (rfg::field<int>(light, rfg::off::VehicleLight_type) != kHeadLight) continue;
            // a headlight with its lit mesh's tags (as the game starts its coronas), unbroken
            uint8_t* mesh = rfg::field<uint8_t*>(light, rfg::off::VehicleLight_meshLight);
            if (!mesh || rfg::field<int>(mesh, rfg::off::MeshLight_onTags + rfg::off::MeshTags_num) <= 0) continue;
            if (rfg::bit(light, rfg::off::VehicleLight_flags, rfg::off::VehicleLightFlags_isBroken) ||
                rfg::bit(light, rfg::off::VehicleLight_flags, rfg::off::VehicleLightFlags_broken))
                continue;
            // on a part still attached
            const int parent = rfg::field<int>(light, rfg::off::VehicleLight_parent);
            if (parent >= 0 && uint32_t(parent) < components &&
                (rfg::field<uint32_t>(data, rfg::off::VehicleData_components + uint32_t(parent) * rfg::off::VehicleComponent_size +
                                                rfg::off::VehicleComponent_flags) &
                 kDetached))
                continue;
            float p[3], m[9];  // the tag's position, its orientation (matrix: rvec, uvec, fvec)
            if (!get_tag(car, int((i | kLightTag) << 16), p, m, nullptr, nullptr)) continue;
            bool finite = true;
            for (int k = 0; k < 3; ++k) finite = finite && std::isfinite(p[k]) && std::isfinite(m[6 + k]);
            if (!finite) continue;
            for (int k = 0; k < 3; ++k) {
                sum[k] += p[k];
                forward[k] += m[6 + k];
            }
            ++count;
        }
        *lamps = count;
        const float length2 = forward[0] * forward[0] + forward[1] * forward[1] + forward[2] * forward[2];
        if (!count || !(length2 >= 1e-6f)) return 2;
        const float inverse = 1.0f / std::sqrt(length2);
        for (int k = 0; k < 3; ++k) {
            direction[k] = forward[k] * inverse;
            // a little ahead of the lamps, so the car's own front is not lit from inside
            position[k] = sum[k] / float(count) + direction[k] * kAhead;
        }
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
}

bool live(const Spot& s, int64_t now) { return s.frame <= now && now - s.frame <= kStaleFrames; }

// Sim thread: the car's spot kept, moved, or let go.
void update(uint8_t* car) {
    float position[3] = {}, direction[3] = {};
    uint32_t lamps = 0;
    const int r = read_spot(car, position, direction, &lamps);
    const int64_t now = session::gameplay_frames();
    std::lock_guard<std::mutex> lock(g_mutex);
    ++g_updates;
    if (lamps > g_lamps_most) g_lamps_most = lamps;
    uint32_t at = g_count;
    for (uint32_t i = 0; i < g_count; ++i)
        if (g_spots[i].car == car) {
            at = i;
            break;
        }
    if (r != 1) {
        g_unreadable += r < 0 ? 1 : 0;
        g_no_lamp += r == 2 ? 1 : 0;
        g_lit += r == 2 ? 1 : 0;
        if (at < g_count) g_spots[at] = g_spots[--g_count];
        return;
    }
    ++g_lit;
    if (at == g_count) {
        if (g_count == kMaxCars) {  // full: the oldest goes, unless every car is still updated
            uint32_t oldest = 0;
            for (uint32_t i = 1; i < g_count; ++i)
                if (g_spots[i].frame < g_spots[oldest].frame) oldest = i;
            if (live(g_spots[oldest], now)) {
                ++g_full;
                return;
            }
            at = oldest;
        } else {
            ++g_count;
        }
    }
    Spot& s = g_spots[at];
    s.car = car;
    s.frame = now;
    for (int k = 0; k < 3; ++k) {
        s.position[k] = position[k];
        s.direction[k] = direction[k];
    }
}

// vehicle_effects_process_lights(vehicle*): a car's lights each frame, after its physics step (sim thread). The game turns
// its headlights on or off for the hour first; its spot follows.
void(__cdecl* o_process_lights)(uint8_t*) = nullptr;
void __cdecl d_process_lights(uint8_t* car) {
    o_process_lights(car);
    if (car && active::on()) update(car);
}

// Sim thread, after each frame: at the main menu and during a load no car of the world before stays.
void on_frame(int game_state) {
    if (game_state != 0 /* GS_MAINMENU */ && game_state != 2 /* GS_LOAD */ && game_state != 48 /* GS_MAINMENU_IDLE */) return;
    std::lock_guard<std::mutex> lock(g_mutex);
    g_cleared += g_count;
    g_count = 0;
}

void report(bool) {
    if (!g_on) return;
    std::lock_guard<std::mutex> lock(g_mutex);
    LOG("headlights (Lights.Headlights): %llu car light updates, %llu with the headlights lit (%llu of them with none left "
        "unbroken and attached; at most %u headlights on a car), %llu unreadable; spots handed over in %llu of %llu frames, "
        "%.2f a frame with any (%llu at most), %llu faded out with distance; cars let go: %llu no longer updated, %llu at a "
        "menu or a load; %llu lit cars past the %u kept",
        static_cast<unsigned long long>(g_updates), static_cast<unsigned long long>(g_lit),
        static_cast<unsigned long long>(g_no_lamp), g_lamps_most, static_cast<unsigned long long>(g_unreadable),
        static_cast<unsigned long long>(g_collects_with), static_cast<unsigned long long>(g_collects),
        g_collects_with ? double(g_handed) / double(g_collects_with) : 0.0, static_cast<unsigned long long>(g_most),
        static_cast<unsigned long long>(g_faded), static_cast<unsigned long long>(g_aged),
        static_cast<unsigned long long>(g_cleared), static_cast<unsigned long long>(g_full), kMaxCars);
}

}  // namespace

bool enabled() { return g_on; }

bool install(const Config& cfg) {
    g_cars = uint32_t(cfg.lights_headlights < 0 ? 0 : cfg.lights_headlights > int(kMaxSpots) ? int(kMaxSpots) : cfg.lights_headlights);
    const double brightness = cfg.lights_headlight_brightness;
    g_brightness = float(brightness > 0.0 ? (brightness < 100.0 ? brightness : 100.0) : 0.0);
    g_fixture = float(cfg.lights_fixture);
    if (!g_cars || !(g_brightness > 0.0f)) {
        LOG("headlights (Lights.Headlights): off");
        return true;
    }
    // every name found (a name missing in OpenRFG64's PDB is 0; of the offsets only the car's data and the tag count are
    // 0 where they are found, and no bit here is the first of its struct)
    namespace o = rfg::off;
    const bool names = rfg::rva::vehicle_effects_process_lights && rfg::rva::vehicle__get_tag_world_coords && o::Object_flags &&
                       o::ObjectFlags_dontUseMe && o::Vehicle_rdd && o::VehicleRdd_loaded && o::Vehicle_flags &&
                       o::VehicleFlags_engineRunning && o::VehicleFlags_headlightsOn && o::VehicleData_numComponents &&
                       o::VehicleData_components && o::VehicleData_numLights && o::VehicleData_lights && o::VehicleComponent_size &&
                       o::VehicleComponent_flags && o::VehicleLight_size && o::VehicleLight_parent && o::VehicleLight_meshLight &&
                       o::VehicleLight_type && o::VehicleLight_flags && o::VehicleLightFlags_isBroken && o::VehicleLightFlags_broken &&
                       o::MeshLight_onTags;
    if (!names) {
        LOG("headlights (Lights.Headlights): off: the game's names for its cars' lights not found");
        return true;
    }
    g_test_always = cfg.test_headlights_always;
    if (!hooks::create(rfg::rva::vehicle_effects_process_lights, &d_process_lights, &o_process_lights,
                       "vehicle_effects_process_lights")) {
        LOG("headlights (Lights.Headlights): off: the hook on the cars' light update could not be placed");
        return false;
    }
    g_on = true;
    session::add_frame_callback(&on_frame);
    session::add_flush_handler(&report);
    LOG("headlights (Lights.Headlights): the nearest %u cars with their headlights lit get a spot light each (brightness "
        "%.2f), path traced with the game's lights%s",
        g_cars, double(g_brightness), g_test_always ? "; Test: any car with its engine running counts as lit" : "");
    return true;
}

uint32_t collect(const float camera[3], rfgrt_scene_light* out, uint32_t max) {
    if (!g_on || !out || !max) return 0;
    const int64_t now = session::gameplay_frames();
    struct Nearby {  // (not `near`: windows.h defines near and far as nothing)
        float distance2;
        uint32_t index;
    };
    Nearby nearby[kMaxCars];
    uint32_t n = 0;
    uint32_t written = 0;
    bool sample = false;
    float sample_distance = 0.0f;
    Spot sample_spot = {};
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        ++g_collects;
        for (uint32_t i = 0; i < g_count;) {
            const Spot& s = g_spots[i];
            if (!live(s, now)) {  // a car no longer updated: gone
                g_spots[i] = g_spots[--g_count];
                ++g_aged;
                continue;
            }
            float d2 = 0.0f;
            for (int k = 0; k < 3; ++k) d2 += (s.position[k] - camera[k]) * (s.position[k] - camera[k]);
            nearby[n++] = {d2, i};
            ++i;
        }
        const uint32_t take = std::min(n, std::min(g_cars, max));
        std::partial_sort(nearby, nearby + take, nearby + n,
                          [](const Nearby& a, const Nearby& b) { return a.distance2 < b.distance2; });
        const float cos_hotspot = std::cos(kHotspot), cos_falloff = std::cos(kFalloff);
        for (uint32_t t = 0; t < take; ++t) {
            const Spot& s = g_spots[nearby[t].index];
            const float distance = std::sqrt(nearby[t].distance2);
            // VOM's distance fade (rl_dynamic_lights_fade): full until the last quarter of the distance past the reach
            const float edge = std::max(distance - kRange, 0.0f);
            const float fade = std::min(std::max((kFadeDistance - edge) / (kFadeDistance * 0.25f), 0.0f), 1.0f);
            if (!(fade > 0.0f)) {
                ++g_faded;
                continue;
            }
            rfgrt_scene_light& l = out[written++];
            for (int k = 0; k < 3; ++k) {
                l.position[k] = s.position[k];
                l.direction[k] = s.direction[k];
                l.color[k] = kColor[k] * g_brightness * fade;
            }
            l.range = kRange;
            l.range_start = kRangeStart;
            l.cos_hotspot = cos_hotspot;
            l.cos_falloff = cos_falloff;
            l.source_radius = kSourceRadius;
            l.fixture = g_fixture;
            l.type = 2;
            if (t == 0) {
                sample_spot = s;
                sample_distance = distance;
            }
        }
        g_collects_with += written ? 1 : 0;
        g_handed += written;
        g_most = written > g_most ? written : g_most;
        // the nearest spot now and then (a frame every 30 s at most)
        static int64_t s_last = -100000;
        if (written && now - s_last >= 1800) {
            s_last = now;
            sample = true;
        }
    }
    if (sample)
        LOG("headlights (Lights.Headlights): gameplay frame %lld: %u cars lit, %u spots handed over; the nearest %.1f m from "
            "the camera, at (%.1f %.1f %.1f) towards (%.2f %.2f %.2f)",
            static_cast<long long>(now), n, written, double(sample_distance), double(sample_spot.position[0]),
            double(sample_spot.position[1]), double(sample_spot.position[2]), double(sample_spot.direction[0]),
            double(sample_spot.direction[1]), double(sample_spot.direction[2]));
    return written;
}

}  // namespace headlights
