/* gx9q.c: gx.c at render.scale=9 in units of 4 DS lines (36 lines; render.gengis_units=2), see gx.c's GX_BIG */
#define GX_SCALE 9
#define GX_QUARTER 1
#define GX_BIG_NAME(x) gx9q_##x
#include "gx.c"
