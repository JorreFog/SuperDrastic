/* gx5e.c: gx.c at render.scale=5 in units of 2 DS lines (10 lines; render.gengis_units=3), see gx.c's GX_BIG */
#define GX_SCALE 5
#define GX_EIGHTH 1
#define GX_BIG_NAME(x) gx5e_##x
#include "gx.c"
