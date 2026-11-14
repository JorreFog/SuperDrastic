/* gx8e.c: gx.c at render.scale=8 in units of 2 DS lines (16 lines; render.gengis_units=3), see gx.c's GX_BIG */
#define GX_SCALE 8
#define GX_EIGHTH 1
#define GX_BIG_NAME(x) gx8e_##x
#include "gx.c"
