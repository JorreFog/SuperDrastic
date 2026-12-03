// menu-cjk-test.c (BananaLinux #349): a game's name in Korean (or Chinese, Japanese) is drawn from the CJK pixel font
// in the in-game menu even with no language picked (English): before, that font was read only for a translation, so
// the pause menu's title showed every Hangul syllable as a missing-glyph box. Also: a name the menu font covers does
// not read the CJK font (7 MB on a 2 GB handheld).
//   cc -O1 -Isrc -Isrc/third_party/stb -o /tmp/menu-cjk-test tools/menu-cjk-test.c src/lang.c -ldl -lpthread -lm
// Builds src/menu.c into the test (its text functions are static). Fonts: $BANANA_RNDS_FONTS (the folder with
// PixelifySans-*.ttf and fusion-pixel-12px-proportional-zh_hans.ttf, e.g. BananaLinux's ui/assets/rnds/fonts), else
// /usr/share/banana/rnds/fonts; exits 77 (skipped) without them.
#include "../src/menu.c"
#include <stdarg.h>

/* dsflip.c, lid.c, cpugov.c, audio.c, ra.c, resume.c: what menu.c calls, as stubs */
static uint32_t panel[2][640 * 480];
int dsflip_menu_canvas(int i, uint32_t **px, int *pitch, int *w, int *h) { *px = panel[i]; *pitch = 640 * 4; *w = 640; *h = 480; return 0; }
void dsflip_menu_show(int i, int k) { (void)i; (void)k; }
int dsflip_menu_grab_top(uint32_t *dst, int pitch, int w, int h) { (void)dst; (void)pitch; (void)w; (void)h; return 0; }
int dsflip_battery(int *charging) { *charging = 0; return 80; }
int dsflip_drastic_menu(void) { return 0; }
volatile int dsflip_hold, dsflip_swap;
void dsflip_mic_key(int down) { (void)down; }
int lid_home_pressed(void) { return 0; }
int lid_home_on(void) { return 1; }
long long lid_wall_ms(void) { return 0; }
int lid_vol_since(long long since) { (void)since; return 0; }
void dsflip_toast(const char *l1, const char *l2, uint32_t accent, int ms) { (void)l1; (void)l2; (void)accent; (void)ms; }
void cpugov_boost(int ms) { (void)ms; }
void cpugov_menu(int open) { (void)open; }
void SDL_PauseAudio(int on) { (void)on; }
int SDL_PushEvent(void *event) { (void)event; return 1; }
void audio_mute(int on) { (void)on; }
int audio_ui_load(int id, const int16_t *pcm, int frames, int rate, int ch) { (void)id; (void)pcm; (void)frames; (void)rate; (void)ch; return 0; }
void audio_ui_play(int id) { (void)id; }
int audio_mic_meter(float *level, float *floor_, float *thresh) { (void)level; (void)floor_; (void)thresh; return -1; }
void audio_mic_quiet(int on) { (void)on; }
int ra_progress(unsigned *unlocked, unsigned *total) { *unlocked = *total = 0; return 0; }
int ra_recent(ra_recent_t *out, int max) { (void)out; (void)max; return 0; }
int resume_control_button(const char *name) { (void)name; return -1; }   /* -1: the RG DS pad's own numbers */
int resume_menu_save(const char *path, const char *msg, const char *msg2) { (void)path; (void)msg; (void)msg2; return 1; }
int resume_menu_load(const char *path, const char *backup, const char *msg, const char *msg2) { (void)path; (void)backup; (void)msg; (void)msg2; return 1; }
int resume_menu_busy(void) { return 0; }
void resume_press(int b) { (void)b; }
int resume_quit(void) { return 0; }
void resume_quit_nosave(void) {}
int resume_on(void) { return 0; }
int resume_quit_pending(void) { return 0; }
int resume_exit_combo(int *start, int *select, int *menu, int *menu2) { *start = *select = *menu = *menu2 = -1; return 0; }


void dsflip_log(const char* fmt, ...) { if (!getenv("TEST_VERBOSE")) return; va_list a; va_start(a, fmt); vfprintf(stderr, fmt, a); va_end(a); }


static int fails;
static void check(int ok, const char* what) { printf("%s %s\n", ok ? "ok  " : "FAIL", what); if (!ok) fails++; }

// every character of t has a real glyph (not .notdef, the box) in the font the menu draws it from
static int all_glyphs(font* F, const char* t, float px)
{
    for (const char* s = t; *s;) {
        int cp = utf8_next(&s);
        float sc;
        font* g = glyph_font(F, cp, px, &sc);
        if (cp != ' ' && !stbtt_FindGlyphIndex(&g->f, cp)) { printf("     U+%04X has no glyph\n", cp); return 0; }
    }
    return 1;
}
// pixels text_raw lights on a cleared 640x480 canvas
static int lit(font* F, const char* t, float px)
{
    static uint32_t buf[640 * 480];
    memset(buf, 0, sizeof buf);
    canvas c = { buf, 640, 480, 1.0f };
    text_raw(&c, F, t, 10, 10, px, 0xffffff, 0, 0);
    int n = 0;
    for (int i = 0; i < 640 * 480; i++) n += buf[i] != 0;
    return n;
}

int main(void)
{
    const char* dir = getenv("BANANA_RNDS_FONTS");
    if (!dir || !*dir) dir = "/usr/share/banana/rnds/fonts";
    char med[512], reg[512], cjk[512];
    snprintf(med, sizeof med, "%s/PixelifySans-Medium.ttf", dir);
    snprintf(reg, sizeof reg, "%s/PixelifySans-Regular.ttf", dir);
    snprintf(cjk, sizeof cjk, "%s/fusion-pixel-12px-proportional-zh_hans.ttf", dir);
    if (access(med, R_OK) || access(reg, R_OK) || access(cjk, R_OK)) { printf("skip: no fonts in %s\n", dir); return 77; }
    setenv("DSFLIP_FONT_CJK", cjk, 1);
    setenv("BANANA_LANGUAGE", "en", 1);            // English: no translation, so no reason to read the CJK font up front
    setenv("BANANA_LANG_DIR", "/nonexistent", 1);

    // (the menu's setup() reads them so, after the panels: here without panels)
    const char* const pm[] = { med }; const char* const pr[] = { reg };
    check(font_load(&F_MED, pm, 1) && font_load(&F_REG, pr, 1), "menu fonts load");
    check(!lang_active(), "no language active (English)");

    const char* latin = "Pokemon - HeartGold Version (USA)";
    check(all_glyphs(&F_MED, latin, 26) && lit(&F_MED, latin, 26) > 0, "a Latin name draws");
    check(!F_CJK.ok, "a Latin name leaves the CJK font unread");

    const char* hangul = "포켓몬스터 하트골드";   // a Korean title, as in the issue
    check(all_glyphs(&F_MED, hangul, 26), "a Korean name: every syllable has a glyph (no boxes), title size");
    check(all_glyphs(&F_REG, hangul, 13), "a Korean name: every syllable has a glyph (no boxes), small size");
    check(F_CJK.ok, "the CJK font was read for it");
    check(lit(&F_MED, hangul, 26) > 0, "a Korean name draws");
    check(all_glyphs(&F_MED, "ポケットモンスター 金", 26), "a Japanese name: kana and kanji have glyphs");

    printf("%s\n", fails ? "FAILED" : "all passed");
    return fails ? 1 : 0;
}
