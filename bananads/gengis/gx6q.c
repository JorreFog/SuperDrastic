/* gx6q.c: gx.c at render.scale=6 in units of 4 DS lines (24 lines; render.gengis_units=2), see gx.c's GX_BIG */
#define GX_SCALE 6
#define GX_QUARTER 1
#define GX_BIG_NAME(x) gx6q_##x
#include "gx.c"
