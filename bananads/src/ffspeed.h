// kms.ff_speed: fast-forward's speed for its hotkeys (F + X, R2) from the setting's text: "2", "3", or "max" (what the
// in-game menu's Fast-forward row saves for Max) / any number over 3 = 99, as fast as it goes. Anything else: 2.
// (It was read with Config::num, which takes "max" for no number: Max came back as 2x at the next start.)
//
// The menu row shows the live state (Off, 2x, 3x, Max) and, while it is off, the speed saved for the next launch and
// for the hotkey: Off only stops fast-forward for this game; the speed stays saved.
//
// The row's values are the menu's own table's indexes (frontend_kms.cpp's ff_speeds: Off, 2x, 3x, Max), so the row's
// value and the speed it fast-forwards at always agree.
#pragma once
#include <cstdio>
#include <cstdlib>
#include <cstring>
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
inline int ff_menu_speed(const int (&speeds)[4], int v) { return speeds[v]; }
// the live speed -> the row's value: Off while fast-forward is off
inline int ff_menu_value(const int (&speeds)[4], int speed) {
    if (!speed) return 0;
    for (int v = 1; v < (int)(sizeof speeds / sizeof *speeds); v++)
        if (speeds[v] == speed) return v;
    return 3;  // any other speed: as fast as it goes (Max)
}
// the row's value -> its name: Off, 2x, 3x, Max
inline void ff_menu_name(char* buf, size_t n, const int (&speeds)[4], int v) {
    if (!v) snprintf(buf, n, "Off");
    else if (speeds[v] > 3) snprintf(buf, n, "Max");
    else snprintf(buf, n, "%dx", speeds[v]);
}
// the row's label: the value's name, or, while fast-forward is off, the speed saved for the next launch
inline void ff_menu_label(char* buf, size_t n, const int (&speeds)[4], int value, int saved_speed) {
    if (value) {
        ff_menu_name(buf, n, speeds, value);
        return;
    }
    char name[16];
    ff_menu_name(name, sizeof name, speeds, ff_menu_value(speeds, saved_speed));
    snprintf(buf, n, "Off (%s saved)", name);
}
// The menu's language (lang.h): `tr` looks one piece up (lang_tr) and `keep` marks a finished line as already looked
// up (lang_keep, so the menu's own lookup of the value name gives the finished line back as it is).
typedef const char* (*FfTr)(const char*);
typedef void (*FfKeep)(const char*);
// room for the row's label in any language: a translated line runs to several times the English one's bytes
// (Cyrillic, CJK), and a line cut short here would be cut mid-word, or mid-character
constexpr size_t FF_MENU_LABEL_MAX = 128;

// The row's label in the menu's language. A live value's name is one piece, which the menu looks up as it is. While
// fast-forward is off the line also names the saved speed, and it is built here at runtime, so it has to be looked up
// here: the whole line first -- a language with a row for it, exactly or as the pattern "Off (%s saved)", translates
// it in one piece -- and otherwise from its pieces, each looked up on its own, so a language that has "Off" and
// "Max" but no such row keeps them translated instead of showing the English line. The finished line is marked as
// looked up, so the menu does not look it up again as if it were English.
//
// (No language's table has a row for the composed line yet, and none has a word for "saved", so the second form is
// what every language gets today: the row's own words translated, and nothing English left in it. The composed line
// is what /run/banana/lang-missing-bananads.txt then lists for the translator, and one row "Off (%s saved)" per
// language is all it takes to get the full sentence.)
inline void ff_menu_label_tr(char* buf, size_t n, const int (&speeds)[4], int value, int saved_speed, FfTr tr,
                             FfKeep keep) {
    if (value) {  // one piece: the menu's own lookup translates it
        ff_menu_name(buf, n, speeds, value);
        return;
    }
    char whole[64], name[16];
    ff_menu_label(whole, sizeof whole, speeds, value, saved_speed);
    ff_menu_name(name, sizeof name, speeds, ff_menu_value(speeds, saved_speed));
    const char* sp = tr(name);
    const char* t = tr(whole);
    if (t && strcmp(t, whole) != 0) {  // (lang_tr hands back a copy of the text when it has no translation)
        // A pattern row fills its %s with the text it is given: give it the speed's name in the language too, or the
        // translated line keeps the English "Max" (an exact row for the English line still wins without a pattern)
        if (strcmp(sp, name) != 0) {
            char line[FF_MENU_LABEL_MAX];
            snprintf(line, sizeof line, "Off (%s saved)", sp);
            const char* t2 = tr(line);
            if (t2 && strcmp(t2, line) != 0) t = t2;
        }
        snprintf(buf, n, "%s", t);
        keep(buf);
        return;
    }
    const char* off = tr("Off");
    if (!strcmp(off, "Off") && !strcmp(sp, name)) {  // no language, or one that translates neither: the line as it is
        snprintf(buf, n, "%s", whole);
        return;
    }
    snprintf(buf, n, "%s (%s)", off, sp);
    keep(buf);
}

// what the row's new value does: the speed to fast-forward at, and the speed to save for the next launch (0: keep the
// saved one: Off only stops fast-forward for this game, so the speed that is saved stays saved)
struct FfChoice {
    int speed;  // the speed to fast-forward at (0: off)
    int save;   // the speed to save for the next launch (0: keep the saved one)
};
inline FfChoice ff_menu_choose(const int (&speeds)[4], int v) {
    FfChoice choice{ff_menu_speed(speeds, v), 0};
    if (v) choice.save = choice.speed;
    return choice;
}
}  // namespace bananads
