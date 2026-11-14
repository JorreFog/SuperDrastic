/* gx5q.c: gx.c at render.scale=5 in units of 4 DS lines (20 lines; render.gengis_units=2), see gx.c's GX_BIG */
#define GX_SCALE 5
#define GX_QUARTER 1
#define GX_BIG_NAME(x) gx5q_##x
#include "gx.c"
