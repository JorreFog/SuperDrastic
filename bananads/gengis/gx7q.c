/* gx7q.c: gx.c at render.scale=7 in units of 4 DS lines (28 lines; render.gengis_units=2), see gx.c's GX_BIG */
#define GX_SCALE 7
#define GX_QUARTER 1
#define GX_BIG_NAME(x) gx7q_##x
#include "gx.c"
