/* touchroute.h - which panel's touchscreen drives DraStic's stylus (dsflip.c), apart for a host test
 * (tools/touch-route-test.c).
 *
 * The stylus is the DS's bottom screen's. With the screens as they are, that is the bottom panel. With them swapped
 * (F + SELECT, or the swap button BananaOS puts on L2), the DS's bottom screen is on the top panel, so the top
 * panel's touchscreen drives it, where there is one: the RG DS has one. The RG DS Plus has none on its top panel,
 * and taking the stylus off the bottom panel left a swapped game with no touch at all (BananaLinux #324, and #333
 * after the swap that sets a game's screens right): there the bottom panel's touchscreen stays the stylus, the
 * place touched on it taken as the same place on the DS's bottom screen, now on the top panel.
 * DraStic's menu is on the bottom panel whatever the swap, and takes the bottom panel's touch (none, in fact: see
 * touch_emit_on). */
#ifndef TOUCHROUTE_H
#define TOUCHROUTE_H

/* 1 the bottom panel's touchscreen, 0 the top panel's.
 *   swapped    the DS's screens are on the other panels
 *   menu       DraStic's menu is up on the bottom panel
 *   top_touch  the top panel has a touchscreen (the RG DS: yes; the RG DS Plus: no) */
static inline int touch_panel(int swapped, int menu, int top_touch)
{
    return swapped && !menu && top_touch ? 0 : 1;
}

#endif
