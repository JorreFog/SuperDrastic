/* gx12q.c: gx.c at render.scale=12 in units of 4 DS lines (48 lines; render.gengis_units=2), see gx.c's GX_BIG */
#define GX_SCALE 12
#define GX_QUARTER 1
#define GX_BIG_NAME(x) gx12q_##x
#include "gx.c"
