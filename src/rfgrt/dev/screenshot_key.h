#pragma once

struct Config;

// Screenshot.Key (F12 in the release settings): the frame on screen, at full size, as a PNG in Screenshot.Folder (empty:
// a "screenshots" folder next to the game's program, made when the first picture is taken), named by the date and
// time; the HUD as shown (the fly camera hides it). On any screen, menus too, with the game's window in front. It works
// with path tracing on or off, in rfg.exe and in OpenRFG64. Test.ScreenshotKeyAt: as if it were pressed at those
// gameplay seconds (into the run folder's screenshots\ unless a folder is set).
namespace screenshot_key {

bool install(const Config& cfg);

}  // namespace screenshot_key
