/*
    BananaDS 2D engine: a fast software 2D renderer for melonDS-based emulators.
    Copyright 2026 ROCKNIXDS contributors. Based on the melonDS 2D engine interface,
    Copyright 2016-2026 melonDS team.

    This file is part of BananaDS.

    BananaDS is free software: you can redistribute it and/or modify it under
    the terms of the GNU General Public License as published by the Free
    Software Foundation, either version 3 of the License, or (at your option)
    any later version.

    BananaDS is distributed in the hope that it will be useful, but WITHOUT ANY
    WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS
    FOR A PARTICULAR PURPOSE. See the GNU General Public License for more details.

    You should have received a copy of the GNU General Public License along
    with BananaDS. If not, see http://www.gnu.org/licenses/.
*/

#ifndef GPU2D_BANANA_H
#define GPU2D_BANANA_H

#include <memory>

#include "NonStupidBitfield.h"

#include "GPU2D.h"
#include "GPU_Soft.h"

namespace melonDS
{

// render.2d_fast (default on): the NEON paths of the Banana 2D engine (output stage, 16-colour text BGs, direct-colour
// bitmaps) and the sprite line's partial clears. Off: the portable code they replace. The same pixels either way.
extern bool Banana2DFast;
// render.2d_verify (tests): each fast path at 3x/4x checked against the reference path on the same line, mismatches
// counted and logged (Banana2DVerifyLog); slow, same pictures
extern bool Banana2DVerify;
void Banana2DVerifyCount(int what, bool same);

// kms.grid_cpu: the LCD grid of ds-grid-2x at render.scale=4 (1:1 on the RG DS Plus's 1024x768) applied as the 2D
// engine writes its 4x output, instead of a GPU pass: lut[0][v] for a cell pixel, lut[1][v] for a grid-line pixel
// (the last column or row of each DS pixel's 4x4 cell), v an output byte (R, G or B). Built from the GPU's own output
// of the shader (shader.c shader_grid4_lut), so the bytes are the shader's. null: off. Set only between frames with the
// 2D thread drained
void BananaSetGrid4(const unsigned char (*lut)[256]);
bool BananaGrid4On();
extern bool Banana3DShare;
extern bool BananaHiresShown;  // render.2d_hires_shown: unit A's 2x quarters 1-3 composited only when its display mode shows them (BananaRenderer2D)
extern bool BananaCapNeedA;  // render.cap_unit_a: unit A drawn on the emulator's thread only while display capture reads its 2D output (BananaRenderer)
extern bool Banana3DWait2D;  // render.3d_wait2d: the 2D thread, not the emulator's, waits for the 3D rows (BananaRenderer)  // render.3d_share: 2D jobs point at Gengis's rows of the 3D frame (BananaRenderer)

// The 2D unit's registers one scanline reads, as GPU2D holds them when the line is drawn (same names as GPU2D's).
// A line is drawn from this copy, so it can be drawn later, on another thread (render.2d_thread).
struct Banana2DRegs
{
    bool Enabled;
    u8 LayerEnable, OBJEnable, ForcedBlank;
    u32 DispCnt;
    u16 BGCnt[4];
    u16 BGXPos[4], BGYPos[4];
    s16 BGRotA[2], BGRotC[2];
    s32 BGXRefInternal[2], BGYRefInternal[2];
    u8 Win0Coords[4], Win1Coords[4], WinCnt[4];
    u8 Win0Active, Win1Active;
    u8 BGMosaicSize[2], OBJMosaicSize[2];
    u32 BGMosaicLine, OBJMosaicLine;
    u16 BlendCnt;
    u8 EVA, EVB, EVY;

    // what Prepare* found changed for this line (the drawing redoes its tables from them)
    bool PalBG, PalOBJ, PalBGStale;       // convert the BG / OBJ standard palette
    bool BGExtChanged, OBJExtChanged;     // the extended palettes' VRAM changed
    bool OAMRebuild;                      // rebuild the sprite table from OAMCopy

    void From(const melonDS::GPU2D& g);
    void FromSprites(const melonDS::GPU2D& g);  // render.2d_fast: only what a sprite line reads
};

// BananaRenderer2D: a drop-in replacement for melonDS's SoftRenderer2D.
//
// It produces the same Output2D line (18-bit colour + layer flags) as SoftRenderer2D, pixel for
// pixel, but is built around whole layer lines instead of per-pixel painter's writes:
//
//   * each enabled BG is rendered into its own 256-pixel line of converted colours (0 = transparent),
//     tile by tile for text BGs (8 pixels per map fetch, palette tables converted once per change),
//     with scroll-only fast paths for bitmap, affine and mixed affine/text BGs;
//   * the window mask is built from the window edges as a few memsets, and applied to a layer line
//     only when windows are on;
//   * mosaic is a post-pass on the layer line;
//   * sprites come from a table rebuilt only when OAM changes, and are drawn into an OBJ line tile-row
//     by tile-row, with the per-pixel attribute bookkeeping of transparent sprite pixels (only
//     observable through OBJ mosaic) kept in a 1-byte side table;
//   * the layers are composited back to front in one SIMD pass that keeps the top (and, when BLDCNT
//     can blend, the second) pixel in registers, skipping everything below the layer(s) that cover
//     the whole line, and writing straight to the output when no colour effect can apply.
class BananaRenderer2D : public Renderer2D
{
public:
    BananaRenderer2D(melonDS::GPU2D& gpu2D, SoftRenderer& parent);
    ~BananaRenderer2D() override;
    bool Init() override { return true; }
    void Reset() override;

    void DrawScanline(u32 line) override;
    void DrawSprites(u32 line) override;
    void VBlank() override {}
    void VBlankEnd() override {}

    // A scanline in two halves, for drawing it on another thread (BananaRenderer, render.2d_thread):
    //  * Prepare* run on the emulator's thread at the line's time. They copy the registers into `regs`, do the
    //    line's side effects on GPU2D (the windows' horizontal state) and GPU (the VRAM flats, the palette and OAM
    //    dirty flags), and note in `regs` what the drawing must redo.
    //  * Draw*From draw the line from `regs` and the memory below; on either thread, one at a time, in order.
    // DrawScanline/DrawSprites are the two back to back.
    //
    // The memory the drawing reads is GPU's (VRAM flats, palette; OAM through OAMCopy), or, after UseCopies, this
    // engine's own copies of it: Prepare* then hand every change (the dirty VRAM blocks, palette halves, OAM) to
    // `copy`, which BananaRenderer applies on the 2D thread just before it draws that line, so each line sees memory
    // as it was at its own time while the emulator goes on changing GPU's.
    void PrepareScanline(Banana2DRegs& regs);
    void PrepareSprites(Banana2DRegs& regs);
    // q3d (2x, unit A): the 3D layer's four quarter lines (q3d[0] == line3d); when BG0 shows the 3D layer the line
    // is composited once per quarter: quarter 0 into Output2D, quarters 1-3 into HiOut, and HiLines is 4 (else 1)
    void DrawScanlineFrom(u32 line, const Banana2DRegs& regs, const u32* line3d, const u32* const* q3d = nullptr,
                          u32* dstOverride = nullptr);
    void ScanlineState(const Banana2DRegs& regs);  // render.2d_skip: DrawScanlineFrom's state, without drawing
    bool InCopies(const void* p) const;
    int CopyRegion(const void* p) const;
    // render.2d_skip at 3x/4x (fast paths): what a scanline reads of the sprite line drawn before it, kept per line
    struct SprSnap { u32 Num; u32 XMin, XMax; u32 Valid; alignas(16) u8 Win[256]; alignas(16) u8 Attr[256]; alignas(16) u32 Line[256]; };
    bool SprSnapSame(const SprSnap& s) const;
    void SprSnapStore(SprSnap& s) const;   // 0 BG VRAM, 1 OBJ VRAM, 2 BG ext pal, 3 OBJ ext pal, 4 palette, 5 OAM, -1 none           // p is in this engine's copies of GPU memory (UseCopies, OAMCopy)
    u32 CacheEpoch = 0;   // render.2d_skip: changed whenever the copies or the drawing state are made anew
    void DrawScanlineHires(u32 line, const u32* const* q3d);   // DrawScanline at 2x
    int HiLines = 1;
    int HiN = 4;    // the quarters a hi-res line has: 4 at 2x, 9 at 3x, 16 at 4x (BananaRenderer::SetHires)
    alignas(16) u32 HiOut[15][256];
    // render.scale 5..15: N * N quarters, 16.. of them in HiOutX (SetHiN makes it); HiQ(k): quarter k + 1's line
    void SetHiN(int n)
    {
        HiN = n;
        HiOutX.reset(n > 16 ? new u32[(size_t)(n - 16) * 256] : nullptr);
    }
    u32* HiQ(int k) { return k < 15 ? HiOut[k] : &HiOutX[(size_t)(k - 15) * 256]; }
    void DrawSpritesFrom(u32 line, const Banana2DRegs& regs);

    typedef void (*CopyFn)(void* ctx, void* dst, const void* src, u32 len);
    void UseCopies(CopyFn copy, void* ctx);   // copy null: back to GPU's memory
    void SetCopyFn(CopyFn copy, void* ctx) { CopyTo = copy; CopyCtx = ctx; }  // (after UseCopies)
    void Resync() { NeedResync = true; CacheEpoch++; }  // copy all of GPU's VRAM flats at the next Prepare*

private:
    SoftRenderer& Parent;

    Banana2DRegs R;             // the registers of the line being drawn
    const u32* Line3D = nullptr; // the 3D layer's line for it
    alignas(8) u16 OAMCopy[512]; // this unit's OAM, copied when the sprite table is rebuilt

    // the memory the drawing reads: GPU's, or the copies (UseCopies)
    u8* BGVRAM; u32 BGVRAMMask;
    u8* OBJVRAM; u32 OBJVRAMMask;
    u8* BGExtMem;               // 4 slots of 16 palettes
    u8* OBJExtMem;              // 16 palettes
    const u8* PalMem;           // BG palette, then OBJ palette at 0x200
    std::unique_ptr<u8[]> CopyMem;
    u32 CopyMemSize = 0;
    CopyFn CopyTo = nullptr;
    void* CopyCtx = nullptr;
    bool NeedResync = false;
    bool ExtPalsResynced = false;
    void PointAtGPU();
    template<u32 Size> void CopyDirty(const NonStupidBitField<Size>& dirty, u8* copy, const u8* flat);
    void DoResync();
    void GetBGVRAM(u8*& data, u32& mask) const { data = BGVRAM; mask = BGVRAMMask; }
    void GetOBJVRAM(u8*& data, u32& mask) const { data = OBJVRAM; mask = OBJVRAMMask; }

    // OBJ line pixel format, the same as melonDS's SoftRenderer2D
    enum : u32
    {
        OBJ_StandardPal = (1<<12),
        OBJ_DirectColor = (1<<15),
        OBJ_BGPrioMask = (0x3<<16),
        OBJ_IsOpaque = (1<<18),
        OBJ_OpaPrioMask = (OBJ_BGPrioMask | OBJ_IsOpaque),
        OBJ_IsSprite = (1<<19),
        OBJ_Mosaic = (1<<20),
    };

    static constexpr int LinePad = 8;

    // one rendered line per BG: colour in the 18-bit format, flag byte = 0x01<<bg, 0 = transparent.
    // padded on both sides so tile renderers can write whole tiles.
    alignas(16) u32 BGLineBuf[4][LinePad + 256 + LinePad];
    u32* BGLine(int bg) { return &BGLineBuf[bg][LinePad]; }

    alignas(16) u32 OBJLine[256];       // melonDS OBJ pixel format, built by DrawSprites
    alignas(16) u8  OBJTransAttr[256];  // attribute bits (>>16) of the last sprite that touched a pixel
    alignas(16) u8  OBJWindow[256];
    alignas(16) u32 OBJColor[256];      // resolved sprite colours for the current line, 0 = none
    alignas(16) u32 OBJPrio[256];
    alignas(16) u8  WindowMask[256];
    alignas(16) u32 Win3D[256];         // Raw3D with windows: WindowMask's BG0 bit (0/1), the 3D step's mask
    alignas(16) u32 TopLine[256];
    alignas(16) u32 SecondLine[256];
    alignas(16) u32 BackdropLine[256];

    // standard palettes converted to the 18-bit format (flag byte 0xFF = opaque marker, 0 = transparent)
    alignas(16) u32 PalBG256[256];  // 256-colour: entry 0 transparent
    alignas(16) u32 PalBG16[256];   // 16-colour: every 16th entry transparent
    alignas(16) u8 PalBG16Planes[16][48];  // PalBG16 by 16-colour palette, as R, G, B planes of 16 bytes
    u32 Backdrop;
    bool PalBGStale, PalOBJStale;

    // BG extended palettes, converted lazily per (slot, palette)
    std::unique_ptr<u32[]> BGExtPalCache;   // [4 slots][16 palettes][256]
    u64 BGExtPalValid;
    // every OBJ palette colour, indexed by an OBJ pixel's low 13 bits: the 16 extended palettes at
    // 0x0000..0x0FFF, the standard palette at OBJ_StandardPal
    std::unique_ptr<u32[]> ObjTable;        // [0x2000]
    bool ObjExtValid;

    // the sprites that can appear at all, from OAM, rebuilt when OAM changes
    struct SpriteEntry
    {
        u8 num;
        u8 ypos;
        u8 boundheight;
        u8 flags;       // 1: rotscale, 2: window, 4: mosaic
        s16 xpos;
        u8 width, height;
        u16 boundwidth;
    };
    SpriteEntry SpriteTab[128];
    int NumSpriteTab;
    u64 SpriteLines[256][2];    // render.2d_fast: bit i set when SpriteTab[i] covers the sprite line (low 8 bits)
    bool SpriteTabStale;

    u32 NumSprites;
    int ObjXMin, ObjXMax;   // screen extent touched by non-window sprites on this line
    int ObjDirtyMin, ObjDirtyMax;  // render.2d_fast: where OBJLine/OBJTransAttr may be nonzero
    bool ObjWinDirty;              // render.2d_fast: OBJWindow may be nonzero
    bool WindowsOn;
    bool Raw3D;         // BG0 is the 3D layer, composited straight from Line3D (no BGLine(0) this scanline)
    u8 LayerDrawn;      // bit per BG: a layer line exists for this scanline
    u8 LayerFull;       // bit per BG: every pixel of the layer line is opaque
    u8 OBJPrioPresent;  // bit per priority: opaque sprite pixels with that priority exist

    void UpdatePalettes(bool bg, bool obj, bool bgStale);
    inline const u32* GetBGExtPal(u32 slot, u32 pal)
    {
        u32 idx = (slot << 4) | pal;
        if (!(BGExtPalValid & (1ULL << idx))) ConvertBGExtPal(idx);
        return &BGExtPalCache[idx << 8];
    }
    void ConvertBGExtPal(u32 idx);
    void ConvertOBJExtPals();

    void CalcWindowMask();
    void ApplyWindowEdges(const u8* coords, u8& active, u8 cnt);
    void ApplyWindow(u32* line, u8 bit);
    void MakeWin3D();
    void VerifyRaw3D(const u32* dst, const u32* const* q3d, bool allq0);
    static void ApplyMosaicX(u32* line, u32 size);

    void DrawBG_3D();
    template<bool bpp8> void DrawBG_Text(u32 line, u32 bgnum);
    void DrawBG_Affine(u32 line, u32 bgnum);
    void DrawBG_Extended(u32 line, u32 bgnum);
    void DrawBG_Large(u32 line);
    template<bool map16> void DrawTiledScroll(u32 bgnum, u32 tilemapaddr, u32 tilesetaddr, u32 coordmask, u32 yshift,
                                              bool wrap, bool extpal, s32 rotX, s32 rotY);
    void DrawBitmap16(u32* out, u32 flag, u32 base, u32 xmask, u32 ymask, u32 yshift, bool wrap,
                      s32 rotA, s32 rotC, s32 rotX, s32 rotY, u32 bgnum);
    void DrawBitmap8(u32* out, u32 flagmask, u32 base, u32 xmask, u32 ymask, u32 yshift, bool wrap,
                     s32 rotA, s32 rotC, s32 rotX, s32 rotY, u32 bgnum);

    void RebuildSpriteTable();
    inline void DrawSpriteEntry(u32 line, const SpriteEntry& e);
    void ApplySpriteMosaicX();
    void ResolveSprites();
    template<bool windows> void ResolveSpritesImpl();
    template<bool windows> void ResolveSpritesNeon(int x0, int x1);
    template<bool window> inline void PutOBJ(s32 x, u32 color, u32 attr);
    inline void PutOBJ4(s32 x, u32 idx4, u32 attr);
    template<bool window> void DrawSprite_Rotscale(u32 num, u32 boundwidth, u32 boundheight, u32 width, u32 height, s32 xpos, s32 ypos);
    template<bool window> void DrawSprite_Normal(u32 num, u32 width, u32 height, s32 xpos, s32 ypos);

    void Composite(u32* outTop, u32* outSecond, bool needSecond);
    // 3x/4x, the 3D layer read raw (render.2d_fast): the layers under and over the 3D step composited once a line
    // (PrepareSplit), then each quarter is its 3D line between them (CompositeSplit): the same top/second pixels
    int PrepareSplit();   // 1: split ready; 0: no split; 2: the 3D step is under a full layer (quarters all alike)
    void CompositeSplit(u32* outTop, u32* outSecond, bool needSecond);
    bool SplitReady = false, SplitSecond = false;
    const u32* SplitWin = nullptr;
    alignas(16) u32 BelowTop[256];
    alignas(16) u32 BelowSec[256];
    alignas(16) u32 AboveTop[256];
    alignas(16) u32 AboveSec[256];
    void CompositeTo(u32* dst);
    template<bool up> void BrightnessPass(u32* dst);
    template<u32 effect> void EffectsPass(u32* dst);
    template<bool up> void BrightnessPassNeon(u32* dst);
    template<u32 effect> void EffectsPassNeon(u32* dst);
    std::unique_ptr<u32[]> HiOutX;   // (SetHiN: quarters 16.. at render.scale 5..15)
};

}

#endif // GPU2D_BANANA_H
