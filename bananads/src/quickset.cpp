// The handheld's quick settings in the in-game menu (quickset.h).
#include "quickset.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <climits>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <dirent.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

extern char** environ;

namespace {

using Argv = std::vector<std::string>;

// ---- what was found ----
struct Paths {
    std::string sys, ns, root, data, run, wpctl, pw_dir, top;
};
Paths& P = *new Paths;  // (the worker reads it: never destroyed, as the locks below)
bool g_active = false;
int g_vol = QS_VOL_NONE;
std::string g_rom;           // the game's file name (per-game-perf.conf's key)
bool g_perf_ok = false;      // banana-perf in the overlay and a game to keep it for
bool g_hh_ok = false;        // the handheld tool in the overlay
// (the worker's locks and queue are never destroyed: a detached thread still waits on them while the process exits,
// and a condition variable's destructor would wait for it forever)
std::mutex& g_caps_mu = *new std::mutex;
std::string& g_caps = *new std::string;  // handheld caps' answer (the worker's), "" until it comes
std::vector<int> g_rows;     // the rows, as qs_refresh found them
int g_at[4] = {0, 0, 0, 0};  // each kind's current value

const char* const PERF_VALUES[] = {"", "powersave", "balanced", "steady", "performance"};
const char* const PERF_NAMES[] = {"As the system's", "Battery saver", "Balanced", "Steady", "Performance"};
const char* const FAN_VALUES[] = {"quiet", "moderate", "aggressive"};
const char* const FAN_NAMES[] = {"Quiet", "Balanced", "Strong"};
const char* const LED_VALUES[] = {"off", "battery", "system", "yellow", "red", "green", "blue", "purple", "pink", "cyan", "white"};
const char* const LED_NAMES[] = {"Off", "Battery", "By system", "Yellow", "Red", "Green", "Blue", "Purple", "Pink", "Cyan", "White"};
constexpr int NPERF = 5, NFAN = 3, NLED = 11;

bool is_dir(const std::string& p) {
    struct stat st;
    return stat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}
bool is_file(const std::string& p) { return access(p.c_str(), F_OK) == 0; }
bool is_exec(const std::string& p) { return access(p.c_str(), X_OK) == 0; }

std::string trim(const std::string& s) {
    size_t b = s.find_first_not_of(" \t\r\n"), e = s.find_last_not_of(" \t\r\n");
    return b == std::string::npos ? "" : s.substr(b, e - b + 1);
}

// ---- the menu's files: banana-ui's settings.cpp getConfValue / setConfValue / perGame / setPerGame, the same rules ----
// "key = value": the last line for the key wins; a shell file's quotes come off
std::string conf_get(const std::string& path, const std::string& key) {
    std::ifstream f(path);
    std::string ln, r;
    while (std::getline(f, ln)) {
        if (ln.empty() || ln[0] == '#') continue;
        size_t eq = ln.find('=');
        if (eq != std::string::npos && trim(ln.substr(0, eq)) == key) r = trim(ln.substr(eq + 1));
    }
    if (r.size() >= 2 && (r[0] == '"' || r[0] == '\'') && r.back() == r[0]) r = r.substr(1, r.size() - 2);
    return r;
}
// a whole file replaced: a copy written, synced and renamed over it (a full card keeps the old one)
bool write_file(const std::string& path, const std::string& text) {
    const std::string tmp = path + ".new";
    FILE* w = fopen(tmp.c_str(), "w");
    if (!w) return false;
    bool ok = fwrite(text.data(), 1, text.size(), w) == text.size();
    ok = fflush(w) == 0 && ok;
    ok = fsync(fileno(w)) == 0 && ok;
    ok = fclose(w) == 0 && ok;
    if (!ok || rename(tmp.c_str(), path.c_str()) != 0) {
        unlink(tmp.c_str());
        return false;
    }
    return true;
}
bool conf_set(const std::string& path, const std::string& key, const std::string& value) {
    std::ifstream f(path);
    if (!f && is_file(path)) return false;  // there but unreadable (a card error): left alone
    std::string ln, out;
    bool done = false;
    while (std::getline(f, ln)) {
        size_t eq = ln.find('=');
        const bool mine = !ln.empty() && ln[0] != '#' && eq != std::string::npos && trim(ln.substr(0, eq)) == key;
        if (mine && done) continue;  // a second line for the key would win over ours
        out += mine ? key + " = " + value : ln;
        out += "\n";
        done |= mine;
    }
    if (!done) out += key + " = " + value + "\n";
    return write_file(path, out);
}
// per-game files: "<rom> = <value>" (the last " = ": a name may have one in it)
std::string per_game_get(const std::string& path, const std::string& rom) {
    std::ifstream f(path);
    std::string ln, r;
    while (std::getline(f, ln)) {
        size_t eq = ln.rfind(" = ");
        if (ln.empty() || ln[0] == '#' || eq == std::string::npos) continue;
        if (ln.substr(0, eq) == rom) r = trim(ln.substr(eq + 3));
    }
    return r;
}
bool per_game_set(const std::string& path, const std::string& rom, const std::string& value) {
    std::string out, ln;
    {
        std::ifstream f(path);
        if (!f && is_file(path)) return false;
        while (std::getline(f, ln)) {
            size_t eq = ln.rfind(" = ");
            if (!ln.empty() && ln[0] != '#' && eq != std::string::npos && ln.substr(0, eq) == rom) continue;
            out += ln + "\n";
        }
    }
    if (!value.empty()) out += rom + " = " + value + "\n";
    if (out.find_first_not_of(" \t\r\n") == std::string::npos) {  // nothing chosen for any game: no file
        unlink(path.c_str());
        return true;
    }
    return write_file(path, out);
}
// a key of a section of an ini file ("[nds]" ... "perf = superdrastic")
std::string ini_get(const std::string& path, const std::string& section, const std::string& key) {
    std::ifstream f(path);
    std::string ln, cur, r;
    while (std::getline(f, ln)) {
        ln = trim(ln);
        if (ln.empty() || ln[0] == '#' || ln[0] == ';') continue;
        if (ln[0] == '[') {
            cur = ln.substr(1, ln.find(']') == std::string::npos ? std::string::npos : ln.find(']') - 1);
            continue;
        }
        size_t eq = ln.find('=');
        if (cur == section && eq != std::string::npos && trim(ln.substr(0, eq)) == key) r = trim(ln.substr(eq + 1));
    }
    return r;
}
// the menu's setting: its card's settings.conf, else the system's defaults (the overlay's /etc/banana/settings.conf)
std::string setting(const std::string& key, const char* def) {
    std::string v = conf_get(P.data + "/settings.conf", key);
    if (v.empty()) v = conf_get(P.root + "/etc/banana/settings.conf", key);
    return v.empty() ? def : v;
}
// the DS's own profile, as the menu runs a game whose own is "As the system's": the card's systems.conf over the
// overlay's (main.cpp: "balanced" where neither has one)
std::string system_perf() {
    std::string v = ini_get(P.data + "/systems.conf", "nds", "perf");
    if (v.empty()) v = ini_get(P.root + "/etc/banana/systems.conf", "nds", "perf");
    return v.empty() ? "balanced" : v;
}
int index_of(const char* const* vals, int n, const std::string& v, int def) {
    for (int i = 0; i < n; i++)
        if (v == vals[i]) return i;
    return def;
}

// ---- running the tools ----
qs_runner g_runner = nullptr;

long long now_ms() {
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000LL + t.tv_nsec / 1000000;
}
// argv's leading NAME=value words go into the program's environment (as env(1) does), the rest is the program; its
// output (up to n - 1 bytes) into out. At most 8 s: a tool that hangs is killed, the menu mustn't wait forever. The
// child runs at normal priority with default signals (the menu's thread is SCHED_FIFO; SIGPIPE is ignored here)
int spawn_run(const char* const* argv, char* out, int n) {
    std::vector<std::string> env_add;
    int a = 0;
    for (; argv[a]; a++) {
        const char* s = argv[a];
        const char* eq = strchr(s, '=');
        if (!eq || eq == s || s[0] == '/') break;
        bool name = true;
        for (const char* c = s; c < eq; c++) name = name && (*c == '_' || (*c >= 'A' && *c <= 'Z') || (*c >= '0' && *c <= '9'));
        if (!name) break;
        env_add.push_back(s);
    }
    if (!argv[a]) return -1;
    std::vector<char*> envp;
    for (char** e = environ; e && *e; e++) {
        bool over = false;
        for (auto& x : env_add) over = over || !strncmp(*e, x.c_str(), x.find('=') + 1);
        if (!over) envp.push_back(*e);
    }
    for (auto& x : env_add) envp.push_back(&x[0]);
    envp.push_back(nullptr);

    int pfd[2] = {-1, -1};
    if (out && n > 0 && pipe2(pfd, O_CLOEXEC) != 0) return -1;
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
    if (pfd[1] >= 0) posix_spawn_file_actions_adddup2(&fa, pfd[1], 1);
    else posix_spawn_file_actions_addopen(&fa, 1, "/dev/null", O_WRONLY, 0);
    posix_spawn_file_actions_addopen(&fa, 2, "/dev/null", O_WRONLY, 0);
    posix_spawnattr_t at;
    posix_spawnattr_init(&at);
    sigset_t none, def;
    sigemptyset(&none);
    sigemptyset(&def);
    sigaddset(&def, SIGPIPE);
    sigaddset(&def, SIGCHLD);
    sched_param sp{};
    posix_spawnattr_setsigmask(&at, &none);
    posix_spawnattr_setsigdefault(&at, &def);
    posix_spawnattr_setschedpolicy(&at, SCHED_OTHER);
    posix_spawnattr_setschedparam(&at, &sp);
    posix_spawnattr_setflags(&at, POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF | POSIX_SPAWN_SETSCHEDULER);
    pid_t pid = -1;
    const int e = posix_spawn(&pid, argv[a], &fa, &at, const_cast<char* const*>(argv + a), envp.data());
    posix_spawn_file_actions_destroy(&fa);
    posix_spawnattr_destroy(&at);
    if (pfd[1] >= 0) close(pfd[1]);
    if (e != 0) {
        if (pfd[0] >= 0) close(pfd[0]);
        return -1;
    }
    const long long t_end = now_ms() + 8000;
    if (pfd[0] >= 0) {
        int got = 0;
        for (;;) {
            const long long left = t_end - now_ms();
            if (left <= 0) break;
            pollfd p{pfd[0], POLLIN, 0};
            if (poll(&p, 1, (int)left) <= 0) break;
            char buf[256];
            const ssize_t r = read(pfd[0], buf, sizeof buf);
            if (r <= 0) break;
            const int k = (int)std::min<ssize_t>(r, n - 1 - got);
            if (k > 0) memcpy(out + got, buf, (size_t)k), got += k;
        }
        out[got] = 0;
        close(pfd[0]);
    }
    int st = 0;
    for (;;) {
        const pid_t w = waitpid(pid, &st, WNOHANG);
        if (w == pid) break;
        if (w < 0 && errno != EINTR) return -1;
        if (now_ms() > t_end) {
            kill(pid, SIGKILL);
            waitpid(pid, &st, 0);
            return -1;
        }
        usleep(2000);
    }
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}
int run(const Argv& av, std::string* out = nullptr) {
    std::vector<const char*> v;
    for (auto& s : av) v.push_back(s.c_str());
    v.push_back(nullptr);
    char buf[512];
    buf[0] = 0;
    const int r = (g_runner ? g_runner : spawn_run)(v.data(), out ? buf : nullptr, out ? (int)sizeof buf : 0);
    if (out) *out = buf;
    return r;
}
// a tool of the menu's (a path in its view), run in its view
Argv in_menu(const char* tool, std::initializer_list<std::string> args) {
    Argv a{P.ns, tool};
    a.insert(a.end(), args.begin(), args.end());
    return a;
}

// ---- the worker: the tools that apply a choice, in order, off the menu's thread ----
std::mutex& g_wm = *new std::mutex;
std::condition_variable& g_wc = *new std::condition_variable;
std::deque<Argv>& g_queue = *new std::deque<Argv>;
bool g_busy = false, g_worker = false;
void worker() {
    pthread_setname_np(pthread_self(), "bds-quickset");
    sched_param sp{};
    pthread_setschedparam(pthread_self(), SCHED_OTHER, &sp);  // (its creator, the presenter, is SCHED_FIFO)
    std::unique_lock<std::mutex> l(g_wm);
    for (;;) {
        g_wc.wait(l, [] { return !g_queue.empty(); });
        Argv a = std::move(g_queue.front());
        g_queue.pop_front();
        g_busy = true;
        l.unlock();
        if (a.size() == 1 && a[0] == "caps") {  // (the handheld's caps: its answer kept)
            std::string out;
            run(in_menu("/usr/libexec/banana/handheld", {"caps"}), &out);
            std::lock_guard<std::mutex> c(g_caps_mu);
            g_caps = out.empty() ? "-" : out;
        } else
            run(a);
        l.lock();
        g_busy = false;
        g_wc.notify_all();
    }
}
void queue(Argv a) {
    std::lock_guard<std::mutex> l(g_wm);
    if (!g_worker) {
        std::thread(worker).detach();
        g_worker = true;
    }
    g_queue.push_back(std::move(a));
    g_wc.notify_all();
}
bool has_cap(const char* cap) {
    std::lock_guard<std::mutex> c(g_caps_mu);
    size_t i = 0;
    const std::string w = cap;
    while ((i = g_caps.find(w, i)) != std::string::npos) {  // a word of its own (caps: a word a line)
        const bool b = i == 0 || g_caps[i - 1] == '\n' || g_caps[i - 1] == ' ';
        const size_t e = i + w.size();
        if (b && (e == g_caps.size() || g_caps[e] == '\n' || g_caps[e] == ' ' || g_caps[e] == '\r')) return true;
        i = e;
    }
    return false;
}
// the menu's volume script, run from its overlay as it is: it needs nothing of the menu's view (the mixer file in
// /run/banana, wpctl, ROCKNIX's settings functions are all there outside it), and the page reads the level twice a
// second while it is open: no namespace and chroot (banana-ns) each time
Argv volume_tool(const std::string& arg, const std::string& arg2 = "") {
    Argv a{P.root + "/usr/libexec/banana/volume", arg};
    if (!arg2.empty()) a.push_back(arg2);
    return a;
}
int kind_of(int i) { return i >= 0 && i < (int)g_rows.size() ? g_rows[i] : -1; }

}  // namespace

extern "C" {

void qs_default_paths(qs_paths* p) {
    const char* top = getenv("BANANADS_TOP");
    p->sys = "/sys";
    p->ns = "/storage/.banana/bin/banana-ns";
    p->root = "/run/banana-root";
    p->data = "/storage/.config/banana-data/banana";  // (the menu's /data/banana: its /data links here)
    p->run = "/run/banana";
    p->wpctl = "/usr/bin/wpctl";
    p->pw_dir = "/run/pipewire";
    p->top = top && *top ? top : "DSI-2";
}

int qs_setup(const qs_paths* p, const char* rom) {
    P = Paths{p->sys, p->ns, p->root, p->data, p->run, p->wpctl, p->pw_dir, p->top};
    std::string r = rom ? rom : "";
    g_rom = r.substr(r.rfind('/') == std::string::npos ? 0 : r.rfind('/') + 1);
    g_active = is_exec(P.ns) && is_dir(P.root + "/usr/libexec/banana");
    g_perf_ok = g_active && !g_rom.empty() && is_file(P.root + "/usr/bin/banana-perf") && is_dir(P.data);
    g_hh_ok = g_active && is_file(P.root + "/usr/libexec/banana/handheld") && is_dir(P.data);
    {
        std::lock_guard<std::mutex> c(g_caps_mu);
        g_caps.clear();
    }
    if (g_active && is_file(P.root + "/usr/libexec/banana/volume") && is_file(P.run + "/mixer")) g_vol = QS_VOL_ROUTE;
    else if (is_exec(P.wpctl)) g_vol = QS_VOL_WPCTL;
    else g_vol = QS_VOL_NONE;
    if (g_hh_ok) queue(Argv{"caps"});  // (asked once, while the game starts: the menu opens long after)
    g_rows.clear();
    return g_active;
}
int qs_active(void) { return g_active; }

int qs_backlight_names(const char* sys, const char* top_conn, char* top, char* bottom, int n) {
    top[0] = bottom[0] = 0;
    const std::string b = std::string(sys) + "/class/backlight";
    std::vector<std::pair<std::string, std::string>> list;  // (DSI host, name); host "~": not under one
    if (DIR* d = opendir(b.c_str())) {
        while (dirent* e = readdir(d)) {
            if (e->d_name[0] == '.' || !is_file(b + "/" + e->d_name + "/brightness")) continue;
            std::string host = "~";
            char rp[PATH_MAX];
            if (realpath((b + "/" + e->d_name + "/device").c_str(), rp)) {
                // the first "/<hex>.dsi" in its device's path (the backlight tool's grep -o '/[0-9a-f]*\.dsi')
                const std::string s = rp;
                for (size_t i = s.find(".dsi"); i != std::string::npos; i = s.find(".dsi", i + 1)) {
                    size_t j = i;
                    while (j > 0 && isxdigit((unsigned char)s[j - 1]) && !isupper((unsigned char)s[j - 1])) j--;
                    if (j > 0 && s[j - 1] == '/') {
                        host = s.substr(j, i + 4 - j);
                        break;
                    }
                }
            }
            list.emplace_back(host, e->d_name);
        }
        closedir(d);
    }
    std::sort(list.begin(), list.end());
    bool all_dsi = !list.empty();
    for (auto& x : list) all_dsi = all_dsi && x.first != "~";
    std::string t, u;
    if (list.size() >= 2 && all_dsi) {
        int k = 2;
        if (top_conn && !strncmp(top_conn, "DSI-", 4) && atoi(top_conn + 4) > 0) k = atoi(top_conn + 4);
        if (k <= (int)list.size()) t = list[(size_t)k - 1].second;
        for (auto& x : list)
            if (x.second != t) {
                u = x.second;
                break;
            }
    } else if (list.size() >= 2) {
        t = "backlight1";
        u = "backlight0";
    } else if (list.size() == 1)
        t = list[0].second;
    snprintf(top, (size_t)n, "%s", t.c_str());
    snprintf(bottom, (size_t)n, "%s", u.c_str());
    return (!t.empty()) + (!u.empty());
}

void qs_backlight_keep(int top_pm, int bottom_pm) {
    if (!g_active || !is_file(P.root + "/usr/libexec/banana/backlight")) return;
    const int pm[2] = {top_pm, bottom_pm};
    for (int s = 0; s < 2; s++)
        if (pm[s] > 0) run(in_menu("/usr/libexec/banana/backlight", {"set", std::to_string(s), std::to_string(pm[s] > 1000 ? 1000 : pm[s])}));
}


int qs_volume_mode(void) { return g_vol; }
int qs_volume_get(void) {
    std::string out;
    if (g_vol == QS_VOL_ROUTE) {
        if (run(volume_tool("get"), &out) != 0) return -1;
        char* end = nullptr;
        const long v = strtol(out.c_str(), &end, 10);
        if (end == out.c_str()) return -1;
        return v < 0 ? 0 : v > 100 ? 100 : (int)v;
    }
    if (g_vol == QS_VOL_WPCTL) {
        if (run(Argv{"PIPEWIRE_RUNTIME_DIR=" + P.pw_dir, P.wpctl, "get-volume", "@DEFAULT_AUDIO_SINK@"}, &out) != 0) return -1;
        // "Volume: 0.45" (" [MUTED]" after it while muted)
        const size_t i = out.find("Volume:");
        if (i == std::string::npos) return -1;
        const char* s = out.c_str() + i + 7;
        char* end = nullptr;
        const double v = strtod(s, &end);
        if (end == s) return -1;
        const int p = (int)(v * 100 + 0.5);
        return p < 0 ? 0 : p > 100 ? 100 : p;
    }
    return -1;
}
int qs_volume_set(int pct) {
    pct = pct < 0 ? 0 : pct > 100 ? 100 : pct;
    if (g_vol == QS_VOL_ROUTE) return run(volume_tool("set", std::to_string(pct))) == 0 ? 0 : -1;
    if (g_vol == QS_VOL_WPCTL)
        return run(Argv{"PIPEWIRE_RUNTIME_DIR=" + P.pw_dir, P.wpctl, "set-volume", "@DEFAULT_AUDIO_SINK@", std::to_string(pct) + "%"}) == 0 ? 0 : -1;
    return -1;
}

void qs_refresh(void) {
    g_rows.clear();
    if (!g_active) return;
    if (g_perf_ok) {
        g_rows.push_back(QS_PERF);
        g_at[QS_PERF] = index_of(PERF_VALUES, NPERF, per_game_get(P.data + "/per-game-perf.conf", g_rom), 0);
    }
    if (g_hh_ok && has_cap("fan")) {
        g_rows.push_back(QS_FAN);
        g_at[QS_FAN] = index_of(FAN_VALUES, NFAN, setting("fan", "quiet"), 0);
    }
    if (g_hh_ok && has_cap("leds")) {
        g_rows.push_back(QS_LEDS);
        g_at[QS_LEDS] = index_of(LED_VALUES, NLED, setting("leds", "system"), 2);
    }
    g_rows.push_back(QS_SHOT);
}
int qs_count(void) { return (int)g_rows.size(); }
int qs_kind(int i) { return kind_of(i); }
const char* qs_label(int i) {
    switch (kind_of(i)) {
    case QS_PERF: return "Performance";
    case QS_FAN: return "Fan";
    case QS_LEDS: return "Stick lights";
    case QS_SHOT: return "Screenshot";
    }
    return "";
}
int qs_values(int i) {
    switch (kind_of(i)) {
    case QS_PERF: return NPERF;
    case QS_FAN: return NFAN;
    case QS_LEDS: return NLED;
    }
    return 0;
}
const char* qs_value_name(int i, int v) {
    const int k = kind_of(i), n = qs_values(i);
    if (v < 0 || v >= n) return "";
    return k == QS_PERF ? PERF_NAMES[v] : k == QS_FAN ? FAN_NAMES[v] : k == QS_LEDS ? LED_NAMES[v] : "";
}
int qs_get(int i) {
    const int k = kind_of(i);
    return k >= 0 && k < 4 ? g_at[k] : 0;
}
void qs_set(int i, int v) {
    const int k = kind_of(i), n = qs_values(i);
    if (n <= 0 || v < 0 || v >= n || v == g_at[k]) return;
    g_at[k] = v;
    if (k == QS_PERF) {
        // kept for the game (the menu's game page and its quick menu read the same file), and the clocks now
        per_game_set(P.data + "/per-game-perf.conf", g_rom, PERF_VALUES[v]);
        queue(in_menu("/usr/bin/banana-perf", {v ? PERF_VALUES[v] : system_perf()}));
    } else if (k == QS_FAN) {
        conf_set(P.data + "/settings.conf", "fan", FAN_VALUES[v]);
        queue(in_menu("/usr/libexec/banana/handheld", {"fan", FAN_VALUES[v]}));
    } else if (k == QS_LEDS) {
        conf_set(P.data + "/settings.conf", "leds", LED_VALUES[v]);
        queue(in_menu("/usr/libexec/banana/handheld", {"leds", LED_VALUES[v]}));
    }
}

int qs_flush(int ms) {
    std::unique_lock<std::mutex> l(g_wm);
    return g_wc.wait_for(l, std::chrono::milliseconds(ms), [] { return g_queue.empty() && !g_busy; }) ? 1 : 0;
}

void qs_shot_dir(const char* data, const char* roms, char* out, int n) {
    const std::string d = data, r = roms;
    snprintf(out, (size_t)n, "%s/screenshots", !is_dir(d) && is_dir(r) ? r.c_str() : d.c_str());
}

void qs_set_runner(qs_runner r) { g_runner = r; }

}  // extern "C"
