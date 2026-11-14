/* gx9e.c: gx.c at render.scale=9 in units of 2 DS lines (18 lines; render.gengis_units=3), see gx.c's GX_BIG */
#define GX_SCALE 9
#define GX_EIGHTH 1
#define GX_BIG_NAME(x) gx9e_##x
#include "gx.c"
