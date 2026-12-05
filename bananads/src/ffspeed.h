// kms.ff_speed: fast-forward's speed for its hotkeys (F + X, R2) from the setting's text: "2", "3", or "max" (what the
// in-game menu's Fast-forward row saves for Max) / any number over 3 = 99, as fast as it goes. Anything else: 2.
// (It was read with Config::num, which takes "max" for no number: Max came back as 2x at the next start.)
//
// The menu row's values are Off, 2x, 3x, Max. Off only stops fast-forward for this game: the speed stays saved, so
// the next start shows the remembered speed again (and the hotkey still turns fast-forward on at it).
#pragma once
#include <cstdlib>
#include <string>

namespace bananads {
inline int ff_speed_of(const std::string& v) {
    if (v == "max") return 99;
    char* end = nullptr;
    const long n = v.empty() ? 2 : strtol(v.c_str(), &end, 10);
    if (v.empty() || *end) return 2;
    return n == 3 ? 3 : n > 3 ? 99 : 2;
}
// The row's value (Off, 2x, 3x, Max) -> the speed to fast-forward at (0: Off)
inline int ff_menu_speed(int v) { return v == 1 ? 2 : v == 2 ? 3 : v == 3 ? 99 : 0; }
// The row's value: the saved speed, or Off once fast-forward is turned off (at a relaunch it starts on the saved speed)
inline int ff_menu_value(int speed, bool off) { return off || speed < 2 ? 0 : speed == 3 ? 2 : speed > 3 ? 3 : 1; }
}  // namespace bananads
