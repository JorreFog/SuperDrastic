/* gx14e.c: gx.c at render.scale=14 in units of 2 DS lines (28 lines; render.gengis_units=3), see gx.c's GX_BIG */
#define GX_SCALE 14
#define GX_EIGHTH 1
#define GX_BIG_NAME(x) gx14e_##x
#include "gx.c"
