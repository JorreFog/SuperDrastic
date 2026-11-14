/* gx11q.c: gx.c at render.scale=11 in units of 4 DS lines (44 lines; render.gengis_units=2), see gx.c's GX_BIG */
#define GX_SCALE 11
#define GX_QUARTER 1
#define GX_BIG_NAME(x) gx11q_##x
#include "gx.c"
