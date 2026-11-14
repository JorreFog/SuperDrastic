/* gx6e.c: gx.c at render.scale=6 in units of 2 DS lines (12 lines; render.gengis_units=3), see gx.c's GX_BIG */
#define GX_SCALE 6
#define GX_EIGHTH 1
#define GX_BIG_NAME(x) gx6e_##x
#include "gx.c"
