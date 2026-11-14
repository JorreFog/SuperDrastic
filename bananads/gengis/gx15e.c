/* gx15e.c: gx.c at render.scale=15 in units of 2 DS lines (30 lines; render.gengis_units=3), see gx.c's GX_BIG */
#define GX_SCALE 15
#define GX_EIGHTH 1
#define GX_BIG_NAME(x) gx15e_##x
#include "gx.c"
