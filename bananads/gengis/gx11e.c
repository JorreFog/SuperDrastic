/* gx11e.c: gx.c at render.scale=11 in units of 2 DS lines (22 lines; render.gengis_units=3), see gx.c's GX_BIG */
#define GX_SCALE 11
#define GX_EIGHTH 1
#define GX_BIG_NAME(x) gx11e_##x
#include "gx.c"
