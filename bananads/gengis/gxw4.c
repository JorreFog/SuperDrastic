/* gxw4.c: gx.c's 4x pipeline with render.widescreen's wide lines (4 * GX_WIDE_PX = 1536 pixels), as gxw4_render_bin
 * (gx.h). Its bins are gx4.c's (two 32-line halves of a 64-line bin, GX_SUB 2) */
#define GX_SCALE 4
#define GX_WIDE 1
#include "gx.c"
