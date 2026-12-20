#include "game/input_poll.h"

#include "core/log.h"
#include "game/rfg.h"
#include "hooks/hooks.h"

namespace input_poll {
namespace {

constexpr int kMaxHandlers = 4;
Handler g_handlers[kMaxHandlers] = {};
int g_count = 0;
bool g_installed = false, g_failed = false;
thread_local bool t_in_controls = false;

using VoidFn = void(__cdecl*)();
VoidFn o_controls_poll = nullptr, o_input_poll = nullptr;

// controls_poll: the gameplay frame's input; its input_poll is the one that takes the frame's state (the game polls the
// input elsewhere too, in menus and loading screens).
void __cdecl d_controls_poll() {
    t_in_controls = true;
    o_controls_poll();
    t_in_controls = false;
}

void __cdecl d_input_poll() {
    if (t_in_controls) {
        uint8_t* next = next_state();
        for (int i = 0; i < g_count; ++i) g_handlers[i](next);
    }
    o_input_poll();
}

}  // namespace

uint8_t* next_state() {
    return static_cast<uint8_t*>(rfg::addr(rfg::rva::Cached_input_states)) +
           size_t(rfg::global<uint8_t>(rfg::rva::Next_cached_input_state)) * rfg::off::CachedInput_size;
}

bool add(Handler handler, const char* who) {
    // (OpenRFG64: a name its PDB lacks is 0)
    if (!rfg::rva::controls_poll || !rfg::rva::input_poll || !rfg::rva::Cached_input_states ||
        !rfg::rva::Next_cached_input_state || !rfg::off::CachedInput_size) {
        LOG("input: this build lacks controls_poll, input_poll or the cached input states: no %s", who);
        return false;
    }
    if (g_count == kMaxHandlers) {
        LOG("input: no room for the %s's handler", who);
        return false;
    }
    if (!g_installed) {
        if (g_failed) return false;
        bool ok = hooks::create(rfg::rva::controls_poll, &d_controls_poll, &o_controls_poll, "controls_poll");
        ok &= hooks::create(rfg::rva::input_poll, &d_input_poll, &o_input_poll, "input_poll");
        if (!ok) {
            g_failed = true;
            LOG("input: the hooks on controls_poll and input_poll failed: no %s", who);
            return false;
        }
        g_installed = true;
    }
    g_handlers[g_count++] = handler;
    return true;
}

}  // namespace input_poll
