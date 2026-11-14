/* gx8q.c: gx.c at render.scale=8 in units of 4 DS lines (32 lines; render.gengis_units=2), see gx.c's GX_BIG */
#define GX_SCALE 8
#define GX_QUARTER 1
#define GX_BIG_NAME(x) gx8q_##x
#include "gx.c"
