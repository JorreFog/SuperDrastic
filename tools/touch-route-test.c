/* Host test (BananaLinux #324): which panel's touchscreen drives DraStic's stylus (src/touchroute.h, used by dsflip.c).
 * With the screens swapped the top panel's, where there is one (the RG DS); the RG DS Plus has none on its top panel,
 * and the bottom panel's stays the stylus there instead of no touch at all.
 *   cc -O2 -Wall -Wextra -Isrc -o /tmp/touch-route-test tools/touch-route-test.c && /tmp/touch-route-test */
#include <stdio.h>
#include "touchroute.h"

static int fails;
static void expect(int got, int want, const char *what)
{
    if (got != want) { fprintf(stderr, "FAIL %s: panel %d, not %d\n", what, got, want); fails++; }
    else printf("  ok: %s\n", what);
}

int main(void)
{
    /* the RG DS: a touchscreen on each panel */
    expect(touch_panel(0, 0, 1), 1, "RG DS, screens as they are: the bottom panel");
    expect(touch_panel(1, 0, 1), 0, "RG DS, swapped: the top panel (the DS's bottom screen is there)");
    expect(touch_panel(1, 1, 1), 1, "RG DS, swapped, DraStic's menu up: the bottom panel (the menu's)");
    /* the RG DS Plus: the bottom panel's only (#324) */
    expect(touch_panel(0, 0, 0), 1, "Plus, screens as they are: the bottom panel");
    expect(touch_panel(1, 0, 0), 1, "Plus, swapped: still the bottom panel, not no touch at all (#324)");
    expect(touch_panel(1, 1, 0), 1, "Plus, swapped, DraStic's menu up: the bottom panel");
    if (fails) { fprintf(stderr, "touch-route-test: %d failed\n", fails); return 1; }
    printf("touch-route-test: all passed\n");
    return 0;
}
