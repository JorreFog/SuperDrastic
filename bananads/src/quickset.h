// quickset.h: the handheld's own quick settings in the in-game menu (menu.c), where the system around BananaDS has the
// tools for them: BananaOS's menu sideloaded on ROCKNIX (the AYN Thor: its files in an overlay at /run/banana-root,
// entered with /storage/.banana/bin/banana-ns). There the Thor button opens BananaDS's menu, not the system's quick
// menu, so BananaDS offers what that one does: each screen's brightness, the volume, the game's performance mode, the
// fan, the stick lights and a screenshot. Each through the same tool the system's menu uses (usr/libexec/banana's
// backlight, volume and handheld, banana-perf), run in the menu's view with banana-ns, so the levels and choices are
// kept where the system keeps them. Without that overlay (BananaOS's own image: the RG DS, the RG DS Plus) nothing here
// is active and the menu is as it was.
//
// Everything runs on the menu's thread except the tools: those go to a thread of its own (qs_set's), or run at once
// where the menu needs the answer (qs_volume_get) or a quit follows (qs_backlight_keep). Nothing here costs the game
// a thing while the menu is closed.
#pragma once
#ifdef __cplusplus
extern "C" {
#endif

// where things are (the tests' own trees; qs_default_paths: the real ones)
typedef struct {
    const char* sys;    // /sys
    const char* ns;     // banana-ns: runs a command in the menu's view
    const char* root;   // the menu's overlay, as seen from here (its files: <root>/usr/libexec/banana/...)
    const char* data;   // the menu's data (settings.conf, per-game-perf.conf), as seen from here
    const char* run;    // the menu's /run/banana (mixer: which sound the volume script turns)
    const char* wpctl;  // PipeWire's wpctl (the volume where there is no script)
    const char* pw_dir; // PipeWire's socket directory (ROCKNIX's system server)
    const char* top;    // the top panel's connector (BANANADS_TOP, DSI-2): which DSI host's backlight is the top's
} qs_paths;
void qs_default_paths(qs_paths* p);

// the probes (files only, no programs) and, where the overlay is there, the handheld's caps asked on the worker; rom:
// the game (its file name keys per-game-perf.conf). Returns qs_active()
int qs_setup(const qs_paths* p, const char* rom);
int qs_active(void);  // the sideload's tools are there: the rows below exist

// the two screens' backlights (sysfs names): BananaOS's backlight tool's choice. Two under DSI hosts (the Thor): by the
// hosts' order, the top connector's (DSI-<k>: the k-th host) the top; two others: backlight1 the top, backlight0 the
// bottom (the RG DS); one: that one, as the top. Returns how many were found; "" for one there isn't
int qs_backlight_names(const char* sys, const char* top_conn, char* top, char* bottom, int n);
// both screens' levels (thousandths; <= 0: leave that one) kept as the system keeps them (the backlight tool's set: its
// file and ROCKNIX's settings), run now: the menu closes, and a quit may follow at once
void qs_backlight_keep(int top_pm, int bottom_pm);

// the volume where BananaOS's own script isn't at /usr/libexec/banana/volume (that one menu.c runs itself, as before)
enum { QS_VOL_NONE, QS_VOL_ROUTE, QS_VOL_WPCTL };   // none / the menu's volume script (from its overlay) / wpctl
int qs_volume_mode(void);
int qs_volume_get(void);       // 0-100, -1 none (runs the tool: from the worker or once at the page's opening)
int qs_volume_set(int pct);    // 0: done

// the choice rows (Performance, Fan, Stick lights) and the action rows (Screenshot): how many, each one's label, its
// values' names and the current one; qs_set keeps the choice (the menu's files) and applies it on the worker
enum { QS_PERF, QS_FAN, QS_LEDS, QS_SHOT };
int qs_count(void);
int qs_kind(int i);            // QS_PERF...: what row i is
const char* qs_label(int i);
int qs_values(int i);          // 0: an action
const char* qs_value_name(int i, int v);
int qs_get(int i);
void qs_set(int i, int v);
void qs_refresh(void);         // the current values read again (the menu's opening: Settings may have changed them)
// waits (up to ms) for the worker's commands still queued; 0 if some were still waiting (the quit)
int qs_flush(int ms);

// screenshot.dir's default: <data>/screenshots where that folder's parent is there (BananaOS: /data), else ROCKNIX's
// <roms>/screenshots where <roms> is there, else the first
void qs_shot_dir(const char* data, const char* roms, char* out, int n);

// (tests) every command goes through this instead of being run: argv, and where its output goes (out NULL: none);
// returns the command's exit status. NULL: run them
typedef int (*qs_runner)(const char* const* argv, char* out, int n);
void qs_set_runner(qs_runner r);

#ifdef __cplusplus
}
#endif
