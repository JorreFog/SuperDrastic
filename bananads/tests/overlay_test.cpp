// The in-game pop-ups' look (src/menu.c bmenu_overlay): ROCKNIXDS's card (light frame, dotted panel, light-banana
// title) by default; with BananaOS's Thor theme (the menu's settings.conf: theme thor-*), the Thor OLED theme's
// "material" card - the dark gradient with a lit top line and a faint hairline, no light frame, the title in the
// accent (Settings > Accent colour), the body in the theme's ink - as banana-ui's own banner draws it. Also the menu's
// settings.conf found where the Thor keeps it (banana_setting). Drawn at the Thor's top screen size, 1920 wide.
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>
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
static void check(bool ok, const char* what) { if (!ok) { printf("FAIL: %s\n", what); failed++; } }
static int R(uint32_t p) { return (p >> 16) & 255; } static int G(uint32_t p) { return (p >> 8) & 255; } static int B(uint32_t p) { return p & 255; }

// a pop-up drawn over a mid-grey frame 1920 wide, once it has slid in
static std::vector<uint32_t> shot(int& rows)
{
	const int w = 1920, h = 1080;
	std::vector<uint32_t> px((size_t)w * h, 0x404040);
	bmenu_popup("Saved", "The game was saved on the card.", 3000);
	bmenu_overlay(px.data(), w, w, h);	// (starts it)
	std::this_thread::sleep_for(std::chrono::milliseconds(400));
	std::fill(px.begin(), px.end(), 0x404040);
	check(bmenu_overlay(px.data(), w, w, h) == 1, "nothing drawn");
	rows = bmenu_overlay_rows(w, h);
	// (OVERLAY_DUMP=<prefix>: the strip written as a PPM per call, for a look)
	if (const char* d = getenv("OVERLAY_DUMP")) {
		static int n = 0;
		std::string f = std::string(d) + std::to_string(n++) + ".ppm";
		if (FILE* o = fopen(f.c_str(), "wb")) {
			fprintf(o, "P6 %d %d 255\n", w, rows + 20);
			for (int i = 0; i < w * (rows + 20); i++) { unsigned char rgb[3] = { (unsigned char)R(px[i]), (unsigned char)G(px[i]), (unsigned char)B(px[i]) }; fwrite(rgb, 1, 3, o); }
			fclose(o);
		}
	}
	return px;
}
// pixels in the title's place (x 78..400, y 14..40 in 640 units: x 234..1200, y 42..120) close to rgb
static int near(const std::vector<uint32_t>& px, uint32_t rgb, int x0, int y0, int x1, int y1, int tol)
{
	int n = 0;
	for (int y = y0; y < y1; y++) for (int x = x0; x < x1; x++) { uint32_t p = px[(size_t)y * 1920 + x];
		if (abs(R(p) - R(rgb)) <= tol && abs(G(p) - G(rgb)) <= tol && abs(B(p) - B(rgb)) <= tol) n++; }
	return n;
}

int main(int argc, char** argv)
{
	const std::string dir = argc > 1 ? argv[1] : "/tmp/overlay-test";
	if (system(("rm -rf '" + dir + "' && mkdir -p '" + dir + "'").c_str()) != 0) return 2;
	const char* font = getenv("TEST_FONT");
	if (font) setenv("BANANADS_MENU_FONT", font, 1);
	const std::string conf = dir + "/settings.conf";

	// the menu's settings found: the variable's file first
	{ FILE* f = fopen(conf.c_str(), "w"); fputs("theme = user:thor-oled\naccent = blue\nlanguage = en\n", f); fclose(f); }
	setenv("BANANADS_BANANA_SETTINGS", conf.c_str(), 1);
	char v[64] = "";
	check(banana_setting("accent", v, sizeof v) && !strcmp(v, "blue"), "banana_setting: accent from BANANADS_BANANA_SETTINGS");
	check(!banana_setting("nonesuch", v, sizeof v), "banana_setting: a missing key found");

	// ROCKNIXDS's card (no Thor theme): its light frame at the card's left edge (x 8 in 640 units: 24..30 here)
	{ FILE* f = fopen(conf.c_str(), "w"); fputs("theme = dark\n", f); fclose(f); }
	int rows = 0;
	std::vector<uint32_t> a = shot(rows);
	check(near(a, 0xf1ede2, 24, 80, 32, 140, 12) > 20, "the default card lost its light frame");

	// the Thor theme: a dark card, no light frame, the title in the accent (Banana's 0xf0b429), the body in the ink
	{ FILE* f = fopen(conf.c_str(), "w"); fputs("theme = user:thor-oled\naccent = yellow\n", f); fclose(f); }
	bmenu_restyle();
	std::this_thread::sleep_for(std::chrono::milliseconds(3200));	// (the last pop-up's time out)
	std::vector<uint32_t> b = shot(rows);
	check(near(b, 0xf1ede2, 24, 80, 32, 140, 12) < 5, "the Thor card has a light frame");
	uint32_t mid = b[(size_t)100 * 1920 + 1500];	// (inside the card, right of the text)
	check(R(mid) < 0x30 && G(mid) < 0x30 && B(mid) < 0x30 && R(mid) > 0x08, "the Thor card isn't the dark material");
	check(near(b, 0xf0b429, 234, 42, 1200, 120, 40) > 40, "the Thor title isn't in Banana's accent");
	check(near(b, 0xffe68a, 234, 42, 1200, 120, 10) < 10, "the Thor title is in ROCKNIXDS's light banana");
	check(near(b, 0xefe9de, 234, 110, 1500, 190, 30) > 40, "the Thor body isn't in the theme's ink");
	// another accent (Settings > Accent colour: Sky in the Thor theme)
	{ FILE* f = fopen(conf.c_str(), "w"); fputs("theme = user:thor-oled\naccent = blue\n", f); fclose(f); }
	bmenu_restyle();
	std::this_thread::sleep_for(std::chrono::milliseconds(3200));
	std::vector<uint32_t> c = shot(rows);
	check(near(c, 0x4cb8ff, 234, 42, 1200, 120, 40) > 40, "the Thor title doesn't follow the accent (Sky)");

	if (!failed) printf("overlay-test: all passed\n");
	return failed ? 1 : 0;
}
