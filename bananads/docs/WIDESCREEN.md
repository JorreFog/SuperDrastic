# render.widescreen: a wider 3D view on the top screen

`render.widescreen=16:9` gives the top screen a 16:9 picture: the DS's own 256x192 in the middle, unchanged, and
more of the 3D scene to its left and right. Made for the AYN Thor's 1920x1080 top panel. Off (the default) changes
nothing: every frame is the same as without it (checked, below).

## Where the idea comes from: WideMelon

[WideMelon](https://github.com/pruefsumme/widemelon) (GPL-3.0-or-later, a melonDS 1.1 fork, read at 6ff56eb,
2026-10-09) does it like this:

- **Projection:** after the clip matrix, every vertex's clip-space x is multiplied by 256/W (W = the view width,
  256..768 pixels, `WIDEMELON_VIEW_WIDTH`), and so are the eight corners of `BOX_TEST`'s box
  ([src/WideMelon.h](https://github.com/pruefsumme/widemelon/blob/6ff56eb3e355c7d1987b66149442ebddf454afa6/src/WideMelon.h),
  [src/GPU3D.cpp](https://github.com/pruefsumme/widemelon/blob/6ff56eb3e355c7d1987b66149442ebddf454afa6/src/GPU3D.cpp)
  `ProjectX` in `SubmitVertex` and `BoxTest`). The clipper still clips to |x| <= w, so it now keeps W/256 times as
  much of the scene; the viewport transform is unchanged (screen x 0..255).
- **Rasterizer:** the OpenGL renderer's target is W * scale wide and every vertex's screen x is multiplied by
  W/256 (`GPU3D_OpenGL.cpp`). The software renderer can't: wide profiles need OpenGL.
- **2D:** the 2D compositor samples the middle 256 of the wide 3D texture (`2DCompositorFS.glsl`), so HUD, sprites
  and BGs stay 256 wide, unstretched, in the middle. The final pass (`FinalPassFS.glsl`) fills the wings with the 3D
  layer alone, only while engine A shows the 3D layer as BG0 (`DISPCNT & 0x10108`), with BLDCNT's brightness effect
  (when BG0 is its first target) and master brightness; black wings otherwise.
- **Per game:** nothing. No patches, no cheats, no list: "results depend on how each game draws its scene; some cull
  objects outside the original view; menus, battles, videos and effects can remain 4:3" (its README). Its open
  [issue #16](https://github.com/pruefsumme/widemelon/issues/16): Mario Kart DS's wings flicker black, because the
  game shows 3D on both screens in turn (display capture, 256 wide) — the fix suggested there is to keep the last
  wings, which BananaDS does.

## How BananaDS does it

| Part | What | Where |
|---|---|---|
| Geometry | clip-space x times 3/4 (vertices, `BOX_TEST`); the viewport transform spreads screen x back by 4/3 around the **viewport's own centre** and moves it 64 pixels right (a sub-viewport stays where the game put it, where WideMelon's spread around x = 0 would shift it). `POS_TEST` untouched | `patches/melonds/0440-...patch` (`GPU3D::SetWide`, `WidenScreenX`) |
| 3D layer | Gengis's pipeline compiled again with 384-pixel lines (64 on each side of the DS's 256: room for 341.3 = 256 * 4/3, a multiple of 64 at every scale as the resolve and the lazy clear need), same kernels, same row layouts (2x: even then odd pixels, 384 each) | `gengis/gxw1.c`, `gxw2.c`, `GX_WIDE` in `gx.c`, `GX_WIDE_PX` in `gx.h` |
| 2D | unchanged: Gengis hands the 2D engine the middle 256 of each wide line (`QuarterRow` + 64) | `src/gengis_renderer.h` |
| Wings | after the frame, `Emu::compose_wide` builds the 340x192 (682x384 at 2x) picture: the 2D engine's screen in the middle, the 3D layer's frame that screen showed (`GengisRenderer3D::Shown`) beside it with WideMelon's brightness rule; black without the 3D scene; the last wings kept one frame (3D on both screens in turn) | `src/emu.cpp` |
| Display | KMS: the top screen's buffers are 340/682 wide; the GPU turn pass (`kms.rotate`) fits each picture by its own shape: the Thor's top panel 1912x1080 (1x) / 1918x1080 (2x) of 1920x1080. Frames are copied into the buffers, not drawn straight in. Bottom screen, touch and the in-game menu as before | `src/frontend_kms.cpp` |
| Headless | `headless.dump_dir` PPMs show the wide top screen (bottom centred under it) | `src/video_headless.cpp` |

Limits: 1x and 2x only (3x/4x lines of 1152/1536 pixels exceed the lazy clear's 16-chunk mask and the 1024-entry
reciprocal tables: `render.scale` 3/4 log "not at 3x" and stay 4:3); Gengis only (`render.renderer=soft` stays 4:3);
no `kms.shader`; the 3D layer's X scroll (`BG0HOFS` on the 3D layer, rare) isn't applied to the wings.

## Per game

`render.widescreen_list` (default `$BANANADS_DATA/widescreen.txt`), a line per game:

    # <game code> 16:9|off  # why
    AMCE 16:9   # e.g.: the race is all 3D
    XXXE off    # e.g.: the characters are 2D sprites standing in the 3D world

`render.widescreen=16:9` widens every game except those listed `off`; `auto` widens only those listed `16:9`. The
launcher can set it for one run (`BANANADS_RENDER_WIDESCREEN=16:9` in `bananads.env` on the Thor). The list ships
empty: no game has been checked yet (games only as the owner's last validation).

Game patches: a game that culls on the CPU with its own 4:3 frustum leaves the wings empty or pops objects in at
their edge; that needs the game's own code changed, which BananaDS already runs per game as Action Replay codes (the
in-game menu's Cheats, `<BANANADS_DATA>/cheats/<game>.mch`, or RetroArch `.cht` files). Community widescreen codes for
specific games go there; none are bundled (none verified).

What to expect, by how a game draws (from the DS's hardware and WideMelon's notes, **not checked on games yet**):

| Kind of scene | Expect | Needs |
|---|---|---|
| 3D world, culled by the hardware clipper or `BOX_TEST` (both widened) | more of the world in the wings | nothing |
| 3D world, culled on the CPU against the game's 4:3 frustum | wings empty or objects popping in at the 4:3 edge | a game code (AR) widening its frustum test, or `off` |
| 2D sprites/BGs standing in a 3D world (2D characters, 2D sky or backgrounds behind 3D) | they stay in the middle 256; the wings show only the 3D (the clear colour where the 2D sky would be) | `off` if it looks wrong |
| 3D on both screens in turn (display capture) | wings kept from the last 3D frame (one-frame hold) | nothing |
| 3D on the bottom screen only | top wings black (the bottom screen stays 4:3) | `off` |
| menus, videos, 2D scenes | black wings (pillarbox) | nothing |

More of the scene passes the clipper, so busy scenes store more polygons (the DS's 2048-polygon / 6144-vertex
limits are reached sooner; what doesn't fit is dropped, as on hardware).

## Checks (PC, headless; no speed numbers from these)

- Off is byte-identical: `~/Projects/thor-rocknix/bananads/wide-check/check-off.sh <aarch64 bananads>` (qemu-aarch64,
  Gengis): dsreal 4200 frames and dsstress-L5 1800 frames at 1x and 2x, every 60th frame's PPM against the branch
  point's. `pc-off.sh` the same on an x86-64 build (melonDS's software renderer).
- On: `render.gengis_verify=1` (each bin again on the reference paths) and `render.gengis_reuse=2` (each reused bin
  rendered and compared) report 0 differences with the wide layer at 1x and 2x on dsreal (as without it; deferred
  shading differs from its reference with or without widescreen).
- `tests/tests.cpp` `test_widescreen_list`: the list's parsing.
