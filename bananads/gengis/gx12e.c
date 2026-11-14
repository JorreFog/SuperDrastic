/* gx12e.c: gx.c at render.scale=12 in units of 2 DS lines (24 lines; render.gengis_units=3), see gx.c's GX_BIG */
#define GX_SCALE 12
#define GX_EIGHTH 1
#define GX_BIG_NAME(x) gx12e_##x
#include "gx.c"
