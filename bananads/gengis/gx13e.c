/* gx13e.c: gx.c at render.scale=13 in units of 2 DS lines (26 lines; render.gengis_units=3), see gx.c's GX_BIG */
#define GX_SCALE 13
#define GX_EIGHTH 1
#define GX_BIG_NAME(x) gx13e_##x
#include "gx.c"
