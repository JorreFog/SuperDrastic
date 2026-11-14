/* gx10e.c: gx.c at render.scale=10 in units of 2 DS lines (20 lines; render.gengis_units=3), see gx.c's GX_BIG */
#define GX_SCALE 10
#define GX_EIGHTH 1
#define GX_BIG_NAME(x) gx10e_##x
#include "gx.c"
