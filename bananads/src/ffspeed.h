// kms.ff_speed: fast-forward's speed for its hotkeys (F + X, R2) from the setting's text: "2", "3", or "max" (what the
// in-game menu's Fast-forward row saves for Max) / any number over 3 = 99, as fast as it goes. Anything else: 2.
// (It was read with Config::num, which takes "max" for no number: Max came back as 2x at the next start.)
//
// The menu row shows the live state (Off, 2x, 3x, Max) and, when off, the speed saved for the next launch and the
// hotkey: Off only stops fast-forward for this game; the speed stays saved.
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
// the live speed -> the row's value: Off while fast-forward is off
inline int ff_menu_value(int speed) { return speed == 2 ? 1 : speed == 3 ? 2 : speed > 3 ? 3 : 0; }
// the row's value -> its name, for the row and for Off's saved-speed label
inline const char* ff_menu_name(int v) { return v == 1 ? "2x" : v == 2 ? "3x" : v == 3 ? "Max" : "Off"; }
}  // namespace bananads
