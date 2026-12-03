// menu_cjk_test.c (BananaLinux #349): a game's name in Korean (or Chinese, Japanese) is drawn from the CJK pixel font
// in the in-game menu even with no language picked (English): before, that font was read only for a translation, so
// the pause menu's title showed every Hangul syllable as a missing-glyph box. Also: a name the menu font covers does
// not read the CJK font (7 MB on a 2 GB handheld).
// Builds src/menu.c into the test (its text functions are static). Fonts: $BANANA_RNDS_FONTS (the folder with
// PixelifySans-*.ttf and fusion-pixel-12px-proportional-zh_hans.ttf, e.g. BananaLinux's ui/assets/rnds/fonts), else
// /usr/share/banana/rnds/fonts; exits 77 (skipped) without them.
#include "menu.c"

// ra.c, as stubs
int ra_progress(unsigned* unlocked, unsigned* total) { *unlocked = *total = 0; return 0; }
int ra_recent(ra_recent_t* out, int max) { (void)out; (void)max; return 0; }
int ra_popup_take(char* l1, int n1, char* l2, int n2, char* badge, int nb, uint32_t* accent, int* ms)
{
    (void)l1; (void)n1; (void)l2; (void)n2; (void)badge; (void)nb; (void)accent; (void)ms; return 0;
}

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
    char med[512], reg[512], cjk[512];   // (reg: only checked for, as the device has it)
    snprintf(med, sizeof med, "%s/PixelifySans-Medium.ttf", dir);
    snprintf(reg, sizeof reg, "%s/PixelifySans-Regular.ttf", dir);
    snprintf(cjk, sizeof cjk, "%s/fusion-pixel-12px-proportional-zh_hans.ttf", dir);
    if (access(med, R_OK) || access(reg, R_OK) || access(cjk, R_OK)) { printf("skip: no fonts in %s\n", dir); return 77; }
    setenv("BANANADS_MENU_FONT", med, 1);       // (the regular font: the installed one, else this one)
    setenv("BANANADS_MENU_FONT_CJK", cjk, 1);
    setenv("BANANA_LANGUAGE", "en", 1);            // English: no translation, so no reason to read the CJK font up front
    setenv("BANANA_LANG_DIR", "/nonexistent", 1);

    check(fonts_ready(), "menu fonts load");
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
