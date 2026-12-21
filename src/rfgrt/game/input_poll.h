#pragma once
#include <cstdint>

// The gameplay frame's input: controls_poll calls input_poll, which makes the "next" cached input state (what the
// keyboard, mouse and controllers did since the last frame) current, and the frame's controls read that. The modules
// that write it or hold it back before the game reads it (test/input_script.h, dev/fly_camera.h) share one pair of hooks
// on those two functions (one detour a function in a module).
namespace input_poll {

// Called on the simulation thread inside controls_poll, just before input_poll takes `next` (a cached_input_state), in
// the order the handlers were added.
using Handler = void (*)(uint8_t* next);

// Adds a handler before the hooks are enabled (hooks::enable_all), placing the hooks the first time. false: this build
// lacks those functions or the input states (OpenRFG64's names), the hooks failed, or there are too many handlers;
// the log says which, naming `who`.
bool add(Handler handler, const char* who);

// The cached input state input_poll makes current next.
uint8_t* next_state();

}  // namespace input_poll
