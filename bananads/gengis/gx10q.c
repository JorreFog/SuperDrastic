/* gx10q.c: gx.c at render.scale=10 in units of 4 DS lines (40 lines; render.gengis_units=2), see gx.c's GX_BIG */
#define GX_SCALE 10
#define GX_QUARTER 1
#define GX_BIG_NAME(x) gx10q_##x
#include "gx.c"
