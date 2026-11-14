/* gxbig.c: render.scale 5..15 (gx.c's GX_BIG): the reciprocal tables for lines and edges of up to 3840 pixels and
 * 2880 lines (the 1x-4x tables stop at 1024 and sit at DraStic's offsets, gx.c), and the per-scale unit functions */
#include <stdint.h>
#include <stddef.h>
#include "gx.h"

uint32_t gx_brecip[GX_BRECIP_N], gx_brecip_u[GX_BRECIP_N];

void gx_big_init(void) {
    if (gx_brecip[1]) return;
    for (uint32_t i = 1; i < GX_BRECIP_N; i++) {   /* (as gx.c's: (0x3fffffff + i) / i, (0x7fffffff + i) / i; 0 at 0) */
        gx_brecip[i] = (0x3fffffffu + i) / i;
        gx_brecip_u[i] = (0x7fffffffu + i) / i;
    }
}

/* (units of 4 DS lines only up to 13x: 4 N + 2 context lines and the walker's overrun of 7 within 64, gx.c) */
#define GX_DECL(n) void gx##n##e_render_unit(const gx_frame *, unsigned, uint32_t *); \
                   void gx##n##q_render_unit(const gx_frame *, unsigned, uint32_t *);
GX_DECL(5) GX_DECL(6) GX_DECL(7) GX_DECL(8) GX_DECL(9) GX_DECL(10) GX_DECL(11) GX_DECL(12) GX_DECL(13)
void gx14e_render_unit(const gx_frame *, unsigned, uint32_t *);
void gx15e_render_unit(const gx_frame *, unsigned, uint32_t *);
#define GX_ROW(n) { gx##n##e_render_unit, gx##n##q_render_unit }
static gx_unit_fn *const units[GX_BIG_MAX - GX_BIG_MIN + 1][2] = {
    GX_ROW(5), GX_ROW(6), GX_ROW(7), GX_ROW(8), GX_ROW(9), GX_ROW(10), GX_ROW(11), GX_ROW(12), GX_ROW(13),
    { gx14e_render_unit, NULL }, { gx15e_render_unit, NULL }
};

gx_unit_fn *gx_big_unit(unsigned scale, unsigned sub) {
    if (scale < GX_BIG_MIN || scale > GX_BIG_MAX || (sub != 8 && sub != 4)) return NULL;
    return units[scale - GX_BIG_MIN][sub == 4];
}
