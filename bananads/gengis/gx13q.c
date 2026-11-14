/* gx13q.c: gx.c at render.scale=13 in units of 4 DS lines (52 lines; render.gengis_units=2), see gx.c's GX_BIG */
#define GX_SCALE 13
#define GX_QUARTER 1
#define GX_BIG_NAME(x) gx13q_##x
#include "gx.c"
