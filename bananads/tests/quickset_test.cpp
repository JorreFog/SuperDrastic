// The in-game menu's handheld quick settings (src/quickset.cpp) against made-up trees: which backlight lights which
// screen, which rows exist where, what each choice writes to the menu's files and which tool it runs with what, the
// volume through the menu's script or wpctl, and the real runner (environment words, output, exit status).
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

#include "quickset.h"

static int fails = 0;
#define CHECK(c)                                                         \
    do {                                                                 \
        if (!(c)) {                                                      \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
            fails++;                                                     \
        }                                                                \
    } while (0)

static std::string T;  // the test's own folder

static void mkdirs(const std::string& p) {
    std::string cur;
    std::stringstream ss(p);
    std::string part;
    while (std::getline(ss, part, '/')) {
        cur += part + "/";
        mkdir(cur.c_str(), 0755);
    }
}
static void put(const std::string& path, const std::string& text, bool exec = false) {
    mkdirs(path.substr(0, path.rfind('/')));
    std::ofstream(path) << text;
    if (exec) chmod(path.c_str(), 0755);
}
static std::string get(const std::string& path) {
    std::ifstream f(path);
    std::stringstream s;
    s << f.rdbuf();
    return s.str();
}

// ---- the runner the tests put in: each command kept, the tools' answers made up ----
static std::mutex mu;
static std::vector<std::string> ran;  // each command, its words joined by spaces
static std::string caps_answer = "fan\nleds\ngpuboost\n", volume_answer = "37\n";
static int fake(const char* const* argv, char* out, int n) {
    std::string line;
    for (int i = 0; argv[i]; i++) line += (i ? " " : "") + std::string(argv[i]);
    {
        std::lock_guard<std::mutex> l(mu);
        ran.push_back(line);
    }
    std::string ans;
    if (line.find("handheld caps") != std::string::npos) ans = caps_answer;
    else if (line.find("volume get") != std::string::npos) ans = volume_answer;
    else if (line.find("get-volume") != std::string::npos) ans = "Volume: 0.45 [MUTED]\n";
    if (out && n > 0) snprintf(out, (size_t)n, "%s", ans.c_str());
    return 0;
}
static std::vector<std::string> take() {
    std::lock_guard<std::mutex> l(mu);
    std::vector<std::string> r;
    r.swap(ran);
    return r;
}
static bool ran_has(const std::vector<std::string>& v, const std::string& s) {
    for (auto& x : v)
        if (x == s) return true;
    return false;
}

// a backlight under /sys/class/backlight whose device is <dev> (a path under sys/devices)
static void backlight(const std::string& sys, const std::string& name, const std::string& dev) {
    mkdirs(sys + "/devices/" + dev);
    put(sys + "/class/backlight/" + name + "/brightness", "100\n");
    put(sys + "/class/backlight/" + name + "/max_brightness", "1000\n");
    symlink((sys + "/devices/" + dev).c_str(), (sys + "/class/backlight/" + name + "/device").c_str());
}

static void test_backlight_names() {
    char t[64], b[64];
    // the AYN Thor: one backlight a DSI host (its panel's), the top screen's on DSI-2 (the second host)
    const std::string thor = T + "/thor-sys";
    backlight(thor, "ae94000.dsi.0", "platform/soc@0/ae00000.display-subsystem/ae94000.dsi/ae94000.dsi.0");
    backlight(thor, "ae96000.dsi.0", "platform/soc@0/ae00000.display-subsystem/ae96000.dsi/ae96000.dsi.0");
    CHECK(qs_backlight_names(thor.c_str(), "DSI-2", t, b, sizeof t) == 2);
    CHECK(!strcmp(t, "ae96000.dsi.0") && !strcmp(b, "ae94000.dsi.0"));
    CHECK(qs_backlight_names(thor.c_str(), "DSI-1", t, b, sizeof t) == 2);
    CHECK(!strcmp(t, "ae94000.dsi.0") && !strcmp(b, "ae96000.dsi.0"));
    CHECK(qs_backlight_names(thor.c_str(), nullptr, t, b, sizeof t) == 2);  // (no connector given: DSI-2's)
    CHECK(!strcmp(t, "ae96000.dsi.0"));
    // the RG DS: two PWM backlights, not under DSI hosts: backlight1 the top
    const std::string rgds = T + "/rgds-sys";
    backlight(rgds, "backlight0", "platform/backlight0");
    backlight(rgds, "backlight1", "platform/backlight1");
    CHECK(qs_backlight_names(rgds.c_str(), "DSI-2", t, b, sizeof t) == 2);
    CHECK(!strcmp(t, "backlight1") && !strcmp(b, "backlight0"));
    // one, and none
    const std::string one = T + "/one-sys";
    backlight(one, "panel", "platform/panel");
    CHECK(qs_backlight_names(one.c_str(), "DSI-2", t, b, sizeof t) == 1);
    CHECK(!strcmp(t, "panel") && b[0] == 0);
    CHECK(qs_backlight_names((T + "/nothing").c_str(), "DSI-2", t, b, sizeof t) == 0);
    CHECK(t[0] == 0 && b[0] == 0);
}

static qs_paths paths(const std::string& base) {
    static std::string s[8];
    s[0] = base + "/sys";
    s[1] = base + "/storage/.banana/bin/banana-ns";
    s[2] = base + "/run/banana-root";
    s[3] = base + "/data/banana";
    s[4] = base + "/run/banana";
    s[5] = base + "/usr/bin/wpctl";
    s[6] = base + "/run/pipewire";
    qs_paths p;
    p.sys = s[0].c_str();
    p.ns = s[1].c_str();
    p.root = s[2].c_str();
    p.data = s[3].c_str();
    p.run = s[4].c_str();
    p.wpctl = s[5].c_str();
    p.pw_dir = s[6].c_str();
    p.top = "DSI-2";
    return p;
}

// BananaOS's own image (the RG DS): no overlay, no wpctl: nothing active, no rows, no volume of its own
static void test_inactive() {
    take();
    const std::string base = T + "/bananaos";
    mkdirs(base + "/data/banana");
    qs_paths p = paths(base);
    CHECK(qs_setup(&p, "/roms/nds/Game.nds") == 0);
    CHECK(!qs_active());
    qs_refresh();
    CHECK(qs_count() == 0);
    CHECK(qs_volume_mode() == QS_VOL_NONE);
    CHECK(qs_volume_get() == -1);
    qs_backlight_keep(500, 500);
    CHECK(qs_flush(1000));
    CHECK(take().empty());  // (nothing run at all)
}

// ROCKNIX with BananaOS's menu sideloaded (the AYN Thor)
static std::string thor_tree(const std::string& base) {
    put(base + "/storage/.banana/bin/banana-ns", "#!/bin/sh\n", true);
    for (const char* t : {"handheld", "volume", "backlight"}) put(base + "/run/banana-root/usr/libexec/banana/" + t, "#!/bin/sh\n", true);
    put(base + "/run/banana-root/usr/bin/banana-perf", "#!/bin/sh\n", true);
    put(base + "/run/banana-root/etc/banana/systems.conf", "[gba]\nperf = powersave\n\n[nds]\nname = Nintendo DS\nperf = superdrastic\n");
    put(base + "/run/banana/mixer", "pipewire @DEFAULT_AUDIO_SINK@\n");
    put(base + "/data/banana/settings.conf", "# the menu's\nlanguage = sv\nfan = aggressive\nleds = blue\n");
    put(base + "/data/banana/per-game-perf.conf", "Other.nds = powersave\nGame.nds = steady\n");
    return base;
}

static void test_thor_rows() {
    take();
    const std::string base = thor_tree(T + "/thor");
    const std::string ns = base + "/storage/.banana/bin/banana-ns";
    qs_paths p = paths(base);
    CHECK(qs_setup(&p, "/storage/roms/nds/Game.nds") == 1);
    CHECK(qs_flush(2000));
    auto r = take();
    CHECK(r.size() == 1 && ran_has(r, ns + " /usr/libexec/banana/handheld caps"));  // (asked once, at the start)
    CHECK(qs_volume_mode() == QS_VOL_ROUTE);
    qs_refresh();
    CHECK(qs_count() == 4);
    CHECK(qs_kind(0) == QS_PERF && qs_kind(1) == QS_FAN && qs_kind(2) == QS_LEDS && qs_kind(3) == QS_SHOT);
    CHECK(!strcmp(qs_label(0), "Performance") && !strcmp(qs_label(3), "Screenshot"));
    CHECK(qs_values(3) == 0);  // (an action)
    // the current values: the game's own mode, the card's settings
    CHECK(!strcmp(qs_value_name(0, qs_get(0)), "Steady"));
    CHECK(!strcmp(qs_value_name(1, qs_get(1)), "Strong"));
    CHECK(!strcmp(qs_value_name(2, qs_get(2)), "Blue"));
    CHECK(qs_value_name(1, 99)[0] == 0 && qs_value_name(1, -1)[0] == 0);

    // the performance mode: kept for this game alone, the clocks set now
    qs_set(0, 4);
    CHECK(qs_flush(2000));
    r = take();
    CHECK(r.size() == 1 && ran_has(r, ns + " /usr/bin/banana-perf performance"));
    CHECK(get(base + "/data/banana/per-game-perf.conf") == "Other.nds = powersave\nGame.nds = performance\n");
    // back to the system's: the game's line goes, the DS's profile (the overlay's systems.conf) applied
    qs_set(0, 0);
    CHECK(qs_flush(2000));
    r = take();
    CHECK(r.size() == 1 && ran_has(r, ns + " /usr/bin/banana-perf superdrastic"));
    CHECK(get(base + "/data/banana/per-game-perf.conf") == "Other.nds = powersave\n");
    // the card's systems.conf over the overlay's
    put(base + "/data/banana/systems.conf", "[nds]\nperf = balanced\n");
    qs_set(0, 1);
    qs_set(0, 0);
    CHECK(qs_flush(2000));
    r = take();
    CHECK(r.size() == 2 && r[0] == ns + " /usr/bin/banana-perf powersave" && r[1] == ns + " /usr/bin/banana-perf balanced");
    // the same value again: nothing run
    qs_set(0, 0);
    CHECK(qs_flush(2000));
    CHECK(take().empty());
    // the last game back to the system's: no file left
    put(base + "/data/banana/per-game-perf.conf", "Game.nds = steady\n");
    qs_refresh();
    qs_set(0, 0);
    CHECK(qs_flush(2000));
    take();
    CHECK(access((base + "/data/banana/per-game-perf.conf").c_str(), F_OK) != 0);

    // the fan and the lights: Settings' keys (its other lines kept), the handheld tool
    qs_set(1, 1);
    qs_set(2, 0);
    CHECK(qs_flush(2000));
    r = take();
    CHECK(r.size() == 2 && r[0] == ns + " /usr/libexec/banana/handheld fan moderate" && r[1] == ns + " /usr/libexec/banana/handheld leds off");
    CHECK(get(base + "/data/banana/settings.conf") == "# the menu's\nlanguage = sv\nfan = moderate\nleds = off\n");
    // out of range: nothing
    qs_set(1, 3);
    qs_set(3, 0);
    CHECK(qs_flush(2000));
    CHECK(take().empty());

    // the volume: the menu's script in its view
    CHECK(qs_volume_get() == 37);
    CHECK(qs_volume_set(105) == 0);
    r = take();
    // (run from the overlay as it is, no banana-ns: the page reads it twice a second)
    const std::string vt = base + "/run/banana-root/usr/libexec/banana/volume";
    CHECK(r.size() == 2 && r[0] == vt + " get" && r[1] == vt + " set 100");
    volume_answer = "";
    CHECK(qs_volume_get() == -1);  // (no answer: the menu keeps what it shows)
    volume_answer = "37\n";
    take();
    // the brightness kept as the backlight tool keeps it, each screen given
    qs_backlight_keep(420, 0);
    qs_backlight_keep(2000, 650);
    r = take();
    CHECK(r.size() == 3 && r[0] == ns + " /usr/libexec/banana/backlight set 0 420" &&
          r[1] == ns + " /usr/libexec/banana/backlight set 0 1000" && r[2] == ns + " /usr/libexec/banana/backlight set 1 650");
    take();
}

// the handheld without lights (caps: the fan alone), and no game file: no Performance row
static void test_thor_caps() {
    take();
    const std::string base = thor_tree(T + "/thor2");
    caps_answer = "fan\n";
    qs_paths p = paths(base);
    CHECK(qs_setup(&p, "") == 1);
    CHECK(qs_flush(2000));
    take();
    qs_refresh();
    CHECK(qs_count() == 2 && qs_kind(0) == QS_FAN && qs_kind(1) == QS_SHOT);
    // "fans" or "ledsx" aren't "fan" / "leds"
    caps_answer = "fans\nledsx\n";
    CHECK(qs_setup(&p, "Game.nds") == 1);
    CHECK(qs_flush(2000));
    take();
    qs_refresh();
    CHECK(qs_count() == 2 && qs_kind(0) == QS_PERF && qs_kind(1) == QS_SHOT);
    caps_answer = "fan\nleds\ngpuboost\n";
    // no menu running (no mixer file): the volume through wpctl, where it is there
    unlink((base + "/run/banana/mixer").c_str());
    put(base + "/usr/bin/wpctl", "#!/bin/sh\n", true);
    CHECK(qs_setup(&p, "Game.nds") == 1);
    CHECK(qs_volume_mode() == QS_VOL_WPCTL);
    CHECK(qs_flush(2000));
    take();
    CHECK(qs_volume_get() == 45);
    CHECK(qs_volume_set(-3) == 0);
    auto r = take();
    CHECK(r.size() == 2 && r[0] == "PIPEWIRE_RUNTIME_DIR=" + base + "/run/pipewire " + base + "/usr/bin/wpctl get-volume @DEFAULT_AUDIO_SINK@" &&
          r[1] == "PIPEWIRE_RUNTIME_DIR=" + base + "/run/pipewire " + base + "/usr/bin/wpctl set-volume @DEFAULT_AUDIO_SINK@ 0%");
}

// the real runner: the environment words, the output, the exit status, a program that isn't there
static void test_runner() {
    qs_set_runner(nullptr);
    const std::string base = T + "/real";
    mkdirs(base + "/data/banana");
    const std::string w = base + "/usr/bin/wpctl";
    put(w, "#!/bin/sh\n[ \"$1\" = get-volume ] && echo \"Volume: 0.62\" && exit 0\n"
           "echo \"$PIPEWIRE_RUNTIME_DIR $*\" > \"$(dirname \"$0\")/args\"\n", true);
    qs_paths p = paths(base);
    CHECK(qs_setup(&p, "Game.nds") == 0);
    CHECK(qs_volume_mode() == QS_VOL_WPCTL);
    CHECK(qs_volume_get() == 62);
    CHECK(qs_volume_set(30) == 0);
    CHECK(get(base + "/usr/bin/args") == base + "/run/pipewire set-volume @DEFAULT_AUDIO_SINK@ 30%\n");
    // a failing tool: no level
    put(w, "#!/bin/sh\nexit 3\n", true);
    CHECK(qs_volume_get() == -1);
    CHECK(qs_volume_set(30) == -1);
    unlink(w.c_str());
    CHECK(qs_volume_get() == -1);  // (not there any more: the spawn fails)
    qs_set_runner(fake);
}

static void test_shot_dir() {
    char o[256];
    mkdirs(T + "/shot/data");
    mkdirs(T + "/shot/storage/roms");
    qs_shot_dir((T + "/shot/data").c_str(), (T + "/shot/storage/roms").c_str(), o, sizeof o);
    CHECK(std::string(o) == T + "/shot/data/screenshots");  // BananaOS: /data
    qs_shot_dir((T + "/shot/nodata").c_str(), (T + "/shot/storage/roms").c_str(), o, sizeof o);
    CHECK(std::string(o) == T + "/shot/storage/roms/screenshots");  // ROCKNIX: its own folder
    qs_shot_dir((T + "/shot/nodata").c_str(), (T + "/shot/noroms").c_str(), o, sizeof o);
    CHECK(std::string(o) == T + "/shot/nodata/screenshots");
}

int main(int argc, char** argv) {
    char tmpl[] = "/tmp/quickset-test-XXXXXX";
    const char* dir = argc > 1 ? argv[1] : mkdtemp(tmpl);
    if (!dir) return 2;
    T = dir;
    if (argc > 1) {  // (a folder of the build's: whatever a run before left there goes first)
        std::string rm = "rm -rf '" + T + "'";
        if (system(rm.c_str())) {}
    }
    mkdirs(T);
    qs_set_runner(fake);
    test_backlight_names();
    test_inactive();
    test_thor_rows();
    test_thor_caps();
    test_runner();
    test_shot_dir();
    {
        std::string rm = "rm -rf '" + T + "'";
        if (system(rm.c_str())) {}
    }
    if (fails) {
        fprintf(stderr, "%d failed\n", fails);
        return 1;
    }
    printf("quickset: all passed\n");
    return 0;
}
