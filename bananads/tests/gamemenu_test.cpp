// The in-game menu (src/menu.c) as BananaOS' Game menu on the AYN Thor: tabs (Game, States, Cheats, Settings) with L / R
// between them, the Game tab's Resume over Save, Load, Restart and Quit, X saving into a States slot, the quit question's
// three ways, B resuming from any tab. A host of its own (bmenu_host): its panels in memory, its presses scripted, its
// saves and loads logged. The bottom panel's pictures in <dir>/*.ppm (the first argument, for a look).
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include <sys/stat.h>
#include <unistd.h>
extern "C" {
#include "menu.h"
#include "ra.h"
#include "lang.h"
int ra_progress(unsigned*, unsigned*) { return 0; }
int ra_recent(ra_recent_t*, int) { return 0; }
int ra_popup_take(char*, int, char*, int, char*, int, uint32_t*, int*) { return 0; }
}

static int failed = 0;
static void check(bool ok, const std::string& what) { if (!ok) { printf("FAIL: %s\n", what.c_str()); failed++; } }

struct Host {
	int w[2] = { 1920, 1240 }, h[2] = { 1080, 1080 };
	std::vector<uint32_t> buf[2];
	std::vector<bmenu_ev> evs;
	size_t at = 0;
	std::string log, dir, name;
	int shots = 0, cheats[3] = { 0, 1, 0 };
	bool quit = false, nosave = false, restarted = false, started = false, gap = false, closed = false;
};
static Host* G;

static int canvas_(void* c, int panel, uint32_t** px, int* pitch, int* w, int* h)
{
	Host* H = (Host*)c;
	H->buf[panel].resize((size_t)H->w[panel] * H->h[panel]);
	*px = H->buf[panel].data(); *pitch = H->w[panel] * 4; *w = H->w[panel]; *h = H->h[panel];
	return 0;
}
static void show_(void* c, int panel, int) { (void)c; (void)panel; }
static int grab_top_(void*, uint32_t* dst, int pitch, int w, int h) { for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) dst[(size_t)y * (pitch / 4) + x] = 0x305080; return 1; }
static void dump(const std::string& what)
{
	Host* H = G;
	const std::string f = H->dir + "/" + H->name + "-" + what + ".ppm";
	if (FILE* o = fopen(f.c_str(), "wb"))
	{
		fprintf(o, "P6 %d %d 255\n", H->w[1], H->h[1]);
		for (uint32_t p : H->buf[1]) { unsigned char rgb[3] = { (unsigned char)(p >> 16), (unsigned char)(p >> 8), (unsigned char)p }; fwrite(rgb, 1, 3, o); }
		fclose(o);
	}
}
// the scripted presses; a "shot" event (kind 99) dumps the bottom panel as it is now
static int poll_(void* c, bmenu_ev* e)
{
	Host* H = (Host*)c;
	// (one press a turn of the menu's loop, so it draws between them; none the first time: the menu drains what is
	// waiting when it opens - the press that opened it)
	if (!H->started) { H->started = true; return 0; }
	if (H->gap) { H->gap = false; return 0; }
	H->gap = true;
	while (H->at < H->evs.size() && H->evs[H->at].kind == 99) { dump(std::to_string(H->evs[H->at].key)); H->at++; }
	if (H->at >= H->evs.size()) { if (H->closed) return 0; H->closed = true; *e = { BM_EV_KEY, BM_MENU, 1, 0, 0 }; H->log += "[ran out]\n"; return 1; }	// (closes it)
	*e = H->evs[H->at++];
	return 1;
}
static int battery_(void*, int* ch) { *ch = 0; return 80; }
static std::string dirStates;
static void state_file_(void*, int slot, char* out, int n) { snprintf(out, n, "%s/slot%d.state", dirStates.c_str(), slot); }
static int save_(void* c, int slot)
{
	((Host*)c)->log += "save " + std::to_string(slot) + "\n";
	char f[512]; state_file_(c, slot, f, sizeof f);
	if (FILE* o = fopen(f, "w")) { fputs("x", o); fclose(o); }
	return 0;
}
static int load_(void* c, int slot) { ((Host*)c)->log += "load " + std::to_string(slot) + "\n"; return 0; }
static void quit_(void* c) { ((Host*)c)->quit = true; ((Host*)c)->log += "quit\n"; }
static void quit_nosave_(void* c) { ((Host*)c)->nosave = true; ((Host*)c)->log += "quit nosave\n"; }
static void restart_(void* c) { ((Host*)c)->restarted = true; ((Host*)c)->log += "restart\n"; }
static void log_(void* c, const char* l) { ((Host*)c)->log += l; }
static int cheat_count_(void*) { return 3; }
static const char* cheat_name_(void*, int i) { static const char* n[3] = { "Infinite health", "Max money", "All items" }; return n[i]; }
static int cheat_get_(void* c, int i) { return ((Host*)c)->cheats[i]; }
static void cheat_set_(void* c, int i, int on) { ((Host*)c)->cheats[i] = on; ((Host*)c)->log += "cheat " + std::to_string(i) + " " + std::to_string(on) + "\n"; }

static bmenu_ev K(int key) { return { BM_EV_KEY, key, 1, 0, 0 }; }
static bmenu_ev Up(int key) { return { BM_EV_KEY, key, 0, 0, 0 }; }
static bmenu_ev SHOT(int n) { return { 99, n, 0, 0, 0 }; }

// one menu session: the presses (each followed by its release), the bottom panel dumped where SHOT stands
static Host run(const std::string& name, const std::string& dir, std::vector<bmenu_ev> script, int start = 0)
{
	static Host h;
	h = Host();
	h.dir = dir; h.name = name;
	for (auto& e : script) { h.evs.push_back(e); if (e.kind == BM_EV_KEY && e.down) h.evs.push_back(Up(e.key)); }
	G = &h;
	bmenu_host H = {};
	H.ctx = &h; H.rom = "/roms/nds/Peel Quest.nds"; H.resume_on = 1;
	H.canvas = canvas_; H.show = show_; H.grab_top = grab_top_; H.poll = poll_; H.battery = battery_;
	H.save = save_; H.load = load_; H.state_file = state_file_; H.quit = quit_; H.quit_nosave = quit_nosave_;
	H.restart = restart_; H.log = log_;
	H.cheat_count = cheat_count_; H.cheat_name = cheat_name_; H.cheat_get = cheat_get_; H.cheat_set = cheat_set_;
	bmenu_init(&H);
	check(bmenu_run(start) == 1, name + ": the menu didn't open (fonts?)");
	return h;
}

int main(int argc, char** argv)
{
	const std::string dir = argc > 1 ? argv[1] : "/tmp/gamemenu-test";
	mkdir(dir.c_str(), 0755);
	// the menu's fonts from BANANADS_DATA (rnds/fonts: the test's caller points it at BananaOS' assets), and the Thor's
	// theme as BananaOS' settings.conf says it
	{ FILE* f = fopen((dir + "/settings.conf").c_str(), "w"); if (f) { fputs("theme = user:thor-oled\nlanguage = en\n", f); fclose(f); } }
	setenv("BANANADS_BANANA_SETTINGS", (dir + "/settings.conf").c_str(), 1);
	// (no font to draw with - BANANADS_DATA unset where BananaOS' assets aren't installed -: skipped, 77, not passed)
	{
		const char* d = getenv("BANANADS_DATA");
		const std::string f = std::string(d ? d : "") + "/rnds/fonts/PixelifySans-Medium.ttf";
		if (access("/usr/share/banana/rnds/fonts/PixelifySans-Medium.ttf", R_OK) != 0 && (!d || access(f.c_str(), R_OK) != 0))
		{
			printf("gamemenu-test: SKIP (no menu fonts: BANANADS_DATA=<BananaOS ui/assets>)\n");
			return 77;
		}
	}
	dirStates = dir + "/states";
	mkdir(dirStates.c_str(), 0755);
	// 1. the Game tab, then R through the tabs (Game, States, Cheats, Settings) and back round to Game; B resumes
	Host a = run("tabs", dir, { K(BM_UP), SHOT(0), K(BM_R), SHOT(1), K(BM_R), SHOT(2), K(BM_R), SHOT(3), K(BM_R), SHOT(4), K(BM_L), K(BM_B) });
	check(a.log.find("[ran out]") == std::string::npos, "tabs: B didn't close the menu from Settings: " + a.log);
	check(!a.quit && !a.nosave, "tabs: quit by moving through the tabs");
	// 2. the Game tab: down to the tiles, Save (slot 1 asked on its page), A; then Load from the States tab, X saving
	// into another slot there
	Host b = run("save", dir, { K(BM_DOWN), K(BM_A), SHOT(0), K(BM_A) });
	check(b.log.find("save 1\n") != std::string::npos, "save: slot 1 not saved: " + b.log);
	Host c = run("states", dir, { K(BM_R), K(BM_RIGHT), SHOT(0), K(BM_X), K(BM_LEFT), K(BM_A) });
	check(c.log.find("save 2\n") != std::string::npos, "states: X didn't save slot 2: " + c.log);
	// 3. Quit asks: A saves the spot and quits; X then A quits without saving; B keeps playing
	Host d = run("quit", dir, { K(BM_DOWN), K(BM_RIGHT), K(BM_RIGHT), K(BM_RIGHT), K(BM_A), SHOT(0), K(BM_A) });
	check(d.quit && !d.nosave, "quit: Save your spot and quit didn't quit: " + d.log);
	Host e = run("quitno", dir, { K(BM_DOWN), K(BM_RIGHT), K(BM_RIGHT), K(BM_RIGHT), K(BM_A), K(BM_X), K(BM_A) });
	check(e.nosave && !e.quit, "quitno: Quit without saving: " + e.log);
	Host f = run("keep", dir, { K(BM_DOWN), K(BM_RIGHT), K(BM_RIGHT), K(BM_RIGHT), K(BM_A), K(BM_B), K(BM_B) });
	check(!f.quit && !f.nosave, "keep: Keep playing quit: " + f.log);
	// 4. the Cheats tab: A turns the first one on
	Host g = run("cheats", dir, { K(BM_R), K(BM_R), SHOT(0), K(BM_A), K(BM_B) });
	check(g.log.find("cheat 0 1\n") != std::string::npos, "cheats: A didn't turn the first on: " + g.log);
	// 5. Restart from the Game tab, asked
	Host r = run("restart", dir, { K(BM_DOWN), K(BM_RIGHT), K(BM_RIGHT), K(BM_A), K(BM_A) });
	check(r.restarted, "restart: " + r.log);
	if (!failed) printf("gamemenu-test: all passed\n");
	return failed ? 1 : 0;
}
