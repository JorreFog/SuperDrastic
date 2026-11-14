/*
    BananaDS 2D engine: a fast software 2D renderer for melonDS-based emulators.
    Copyright 2026 ROCKNIXDS contributors. Based on the melonDS software renderer,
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

#include <string.h>
#ifdef __linux__
#include <pthread.h>
#include <sys/resource.h>
#endif
#include "NDS.h"
#include "Platform.h"
#include "GPU_Banana.h"

#include <chrono>
#include "GPU_ColorOp.h"
#if defined(__aarch64__) && !defined(BANANA_NO_SIMD)
#include <arm_neon.h>
#endif

namespace melonDS
{

BananaRenderer::BananaRenderer(melonDS::NDS& nds)
    : SoftRenderer(nds)
{
    Rend2D_A = std::make_unique<BananaRenderer2D>(GPU.GPU2D_A, *this);
    Rend2D_B = std::make_unique<BananaRenderer2D>(GPU.GPU2D_B, *this);
}

BananaRenderer::~BananaRenderer()
{
    StopWorker();
}

void BananaRenderer::SetHires(QuarterFn fn, void* ctx, QuarterRowsFn rows, int scale)
{
    Drain2D();
    Quarter = fn;
    QuarterCtx = ctx;
    QuarterRows = rows;
    Sc = scale >= 3 && scale <= 15 ? scale : 2;   // (5..15: the AYN Thor's render.scale, generic paths)
    NQ = Sc * Sc;
    NQJ = NQ > 16 ? Sc : NQ;
    QStride = NQ > 16 ? Sc : 1;
    static_cast<BananaRenderer2D&>(*Rend2D_A).SetHiN(NQ);
    for (auto& b : HiFB)
        for (auto& f : b)
        {
            f = std::make_unique<u32[]>(256 * 192 * NQ);
            memset(f.get(), 0, 256 * 192 * NQ * sizeof(u32));
        }
    Recalc16();
}

bool BananaRenderer::GetFramebuffers(void** top, void** bottom)
{
    if (LazyFrames)
        WaitFence(FenceCur);  // (render.2d_lazy: the front frame's last lines may still be being drawn)
    if (Front[0])
    {
        *top = Front[0];
        *bottom = Front[1];
        return true;
    }
    if (!Quarter)
        return SoftRenderer::GetFramebuffers(top, bottom);
    int frontbuf = BackBuffer ^ 1;
    *top = HiFB[frontbuf][0].get();
    *bottom = HiFB[frontbuf][1].get();
    return true;
}

void BananaRenderer::SetOutput(u32* top, u32* bottom)
{
    // the frontend's buffers going away (null): with render.2d_lazy the 2D thread may still be drawing the last
    // frame into them, so it finishes first (a quit without the resume state's drain wrote into unmapped memory)
    if (!top)
    {
        Drain2D();
        if (OutSkipping) OutReset();   // (the 2D thread is idle: drained)
    }
    Out[0] = top;
    Out[1] = bottom;
    if (!top)
        Front[0] = Front[1] = nullptr;
    Recalc16();
}

void BananaRenderer::Recalc16()
{
    Out16 = Want16 && Quarter && Out[0] && Sc <= 4;   // (kms.grid_cpu's grid: the 32-bit writers, packed; not 5x-15x)
}

static bool Rgb565SelfTest();
bool BananaRenderer::SetOutputFormat(bool rgb565)
{
    Drain2D();   // (the jobs made for the old format drawn first: each carries its own, but not mixed in a buffer)
    if (rgb565 && !Want16)
    {
        static int ok = -1;
        if (ok < 0)
        {
            ok = Rgb565SelfTest() ? 1 : 0;
            Platform::Log(ok ? Platform::LogLevel::Info : Platform::LogLevel::Warn,
                "[2d] kms.rgb565: the RGB565 writers %s\n", ok ? "agree with the 32-bit ones, packed (every level, lane, brightness)" :
                "DISAGREE with the 32-bit ones: 32-bit output");
        }
        if (!ok) rgb565 = false;
    }
    if (rgb565 != Want16)
        OutputTouchedAll();   // (render.2d_out_skip: the rows the other format left are drawn again)
    Want16 = rgb565;
    Recalc16();
    return Want16 && Quarter && Sc <= 4;
}

u32* BananaRenderer::LineDst(int screen, u32 line)
{
    if (Out[screen] && Out16) return (u32*)((u16*)Out[screen] + line * 256 * NQ);   // (kms.rgb565)
    if (Out[screen]) return Out[screen] + line * (Quarter ? 256 * NQ : 256);
    if (Quarter) return &HiFB[BackBuffer][screen][line * 256 * NQ];
    return &Framebuffer[BackBuffer][screen][line * 256];
}

// 18-bit RGB to the 32-bit BGRA the frontend takes (melonDS ExpandColor, one pixel)
static inline u32 Expand(u32 c)
{
    u32 r = (c << 18) & 0xFC0000;
    u32 g = (c << 2) & 0xFC00;
    u32 b = (c >> 14) & 0xFC;
    c = r | g | b;
    return c | ((c & 0xC0C0C0) >> 6) | 0xFF000000;
}

// kms.rgb565: a 32-bit output pixel as RGB565 (the top 5/6/5 bits of its bytes; of an expanded 6-bit channel c:
// red, blue c >> 1, green c)
static inline u16 Pack565(u32 p)
{
    return (u16)(((p >> 8) & 0xF800) | ((p >> 5) & 0x07E0) | ((p >> 3) & 0x001F));
}
static void PackRow565(u16* dst, const u32* src, int n)
{
    int i = 0;
#if defined(__aarch64__) && !defined(BANANA_NO_SIMD)
    for (; i + 16 <= n; i += 16)   // (the same bits as Pack565: r8 & 0xF8, g8 >> 2, b8 >> 3)
    {
        const uint8x16x4_t v = vld4q_u8((const u8*)(src + i));   // b g r x planes
        uint8x16x2_t o;
        o.val[0] = vorrq_u8(vshlq_n_u8(vshrq_n_u8(v.val[1], 2), 5), vshrq_n_u8(v.val[0], 3));
        o.val[1] = vorrq_u8(vandq_u8(v.val[2], vdupq_n_u8(0xF8)), vshrq_n_u8(v.val[1], 5));
        vst2q_u8((u8*)(dst + i), o);
    }
#endif
    for (; i < n; i++) dst[i] = Pack565(src[i]);
}

void BananaRenderer::FillLine(u32* dst, u32 val)
{
    for (int i = 0; i < 256; i++)
        dst[i] = val;
}

#if defined(__aarch64__) && !defined(BANANA_NO_SIMD)
// 16 pixels at a time, one plane per byte (ld4/st4): out byte = (c << 2) | (c >> 4), the top two bits of the 6-bit
// channel repeated (Expand); with master brightness on the 6-bit channels first, exactly ColorBrightnessUp(c, f, 0)
// and ColorBrightnessDown(c, f, 0xF) (each channel's result fits in its 6 bits, so the packed masks drop nothing)
static inline uint8x16_t Expand6(uint8x16_t c)
{
    uint8x16_t t = vshlq_n_u8(c, 2);
    return vsriq_n_u8(t, t, 6);
}
#endif

// kms.grid_cpu (GPU2D_Banana.h): the grid's byte tables, for 8-bit output bytes and for the 6-bit channels the NEON
// paths hold before Expand6 (Grid6[c][v] = Grid8[c][Expand6(v)])
static bool Grid4 = false;
alignas(16) static u8 Grid8[2][256];
alignas(16) static u8 Grid6[2][64];
static bool Grid4SelfTest();
void BananaSetGrid4(const unsigned char (*lut)[256])
{
    Grid4 = false;
    if (!lut) return;
    for (int c = 0; c < 2; c++)
    {
        for (int v = 0; v < 256; v++) Grid8[c][v] = lut[c][v];
        for (int v = 0; v < 64; v++) Grid6[c][v] = lut[c][(v << 2) | (v >> 4)];
    }
    Grid4 = Grid4SelfTest();
}
bool BananaGrid4On() { return Grid4; }
static inline u32 GridPx(u32 p, int c)
{
    return (p & 0xFF000000u) | (u32)Grid8[c][(p >> 16) & 0xFF] << 16 | (u32)Grid8[c][(p >> 8) & 0xFF] << 8 | Grid8[c][p & 0xFF];
}
#if defined(__aarch64__) && !defined(BANANA_NO_SIMD)

template<int mode>
static inline uint8x16_t Bright6(uint8x16_t c, uint8x8_t f)
{
    c = vandq_u8(c, vdupq_n_u8(0x3F));
    if (mode == 1)
    {
        // c + (((63 - c) * f) >> 4)
        uint8x16_t d = vsubq_u8(vdupq_n_u8(0x3F), c);
        uint8x8_t lo = vshrn_n_u16(vmull_u8(vget_low_u8(d), f), 4);
        uint8x16_t r = vshrn_high_n_u16(lo, vmull_high_u8(d, vcombine_u8(f, f)), 4);
        return vaddq_u8(c, r);
    }
    else
    {
        // c - ((c * f + 15) >> 4)
        uint16x8_t bias = vdupq_n_u16(15);
        uint8x8_t lo = vshrn_n_u16(vmlal_u8(bias, vget_low_u8(c), f), 4);
        uint8x16_t r = vshrn_high_n_u16(lo, vmlal_high_u8(bias, c, vcombine_u8(f, f)), 4);
        return vsubq_u8(c, r);
    }
}

template<int mode>
static void WriteLineNeon(u32* dst, const u32* src, u32 factor)
{
    uint8x8_t f = vdup_n_u8((u8)factor);
    for (int i = 0; i < 256; i += 16)
    {
        uint8x16x4_t s = vld4q_u8((const u8*)(src + i));
        uint8x16_t r = s.val[0], g = s.val[1], b = s.val[2];
        if (mode)
        {
            r = Bright6<mode>(r, f);
            g = Bright6<mode>(g, f);
            b = Bright6<mode>(b, f);
        }
        uint8x16x4_t o;
        o.val[0] = Expand6(b);
        o.val[1] = Expand6(g);
        o.val[2] = Expand6(r);
        o.val[3] = vdupq_n_u8(0xFF);
        vst4q_u8((u8*)(dst + i), o);
    }
}

// 16 direct-colour pixels (display modes 2 and 3) to the three 6-bit channel planes
static inline void Planes15(const u16* p, uint8x16_t& r, uint8x16_t& g, uint8x16_t& b)
{
    uint16x8_t c0 = vld1q_u16(p), c1 = vld1q_u16(p + 8);
    uint16x8_t m = vdupq_n_u16(0x3E);
    r = vcombine_u8(vmovn_u16(vandq_u16(vshlq_n_u16(c0, 1), m)), vmovn_u16(vandq_u16(vshlq_n_u16(c1, 1), m)));
    g = vcombine_u8(vmovn_u16(vandq_u16(vshrq_n_u16(c0, 4), m)), vmovn_u16(vandq_u16(vshrq_n_u16(c1, 4), m)));
    b = vcombine_u8(vmovn_u16(vandq_u16(vshrq_n_u16(c0, 9), m)), vmovn_u16(vandq_u16(vshrq_n_u16(c1, 9), m)));
}

template<int mode>
static void OutputDisplayNeonT(u32* dst, const u16* display, u32 factor)
{
    uint8x8_t f = vdup_n_u8((u8)factor);
    for (int i = 0; i < 256; i += 16)
    {
        uint8x16_t r, g, b;
        Planes15(display + i, r, g, b);
        if (mode)
        {
            r = Bright6<mode>(r, f);
            g = Bright6<mode>(g, f);
            b = Bright6<mode>(b, f);
        }
        uint8x16x4_t o;
        o.val[0] = Expand6(b);
        o.val[1] = Expand6(g);
        o.val[2] = Expand6(r);
        o.val[3] = vdupq_n_u8(0xFF);
        vst4q_u8((u8*)(dst + i), o);
    }
}

// 2x: WriteLine of two 256-pixel lines and ZipLine of the results (a 512-pixel row of their pixels in turn), in one
// pass: the same bytes as the two passes, without the 2 KB in between
template<int mode>
static void WriteZipNeon(u32* dst, const u32* even, const u32* odd, u32 factor)
{
    uint8x8_t f = vdup_n_u8((u8)factor);
    const uint8x16_t ff = vdupq_n_u8(0xFF);
    for (int i = 0; i < 256; i += 16)
    {
        uint8x16x4_t e = vld4q_u8((const u8*)(even + i));
        uint8x16x4_t o = vld4q_u8((const u8*)(odd + i));
        uint8x16_t er = e.val[0], eg = e.val[1], eb = e.val[2];
        uint8x16_t orr = o.val[0], og = o.val[1], ob = o.val[2];
        if (mode)
        {
            er = Bright6<mode>(er, f); eg = Bright6<mode>(eg, f); eb = Bright6<mode>(eb, f);
            orr = Bright6<mode>(orr, f); og = Bright6<mode>(og, f); ob = Bright6<mode>(ob, f);
        }
        er = Expand6(er); eg = Expand6(eg); eb = Expand6(eb);
        orr = Expand6(orr); og = Expand6(og); ob = Expand6(ob);
        uint8x16x4_t lo, hi;
        lo.val[0] = vzip1q_u8(eb, ob); hi.val[0] = vzip2q_u8(eb, ob);
        lo.val[1] = vzip1q_u8(eg, og); hi.val[1] = vzip2q_u8(eg, og);
        lo.val[2] = vzip1q_u8(er, orr); hi.val[2] = vzip2q_u8(er, orr);
        lo.val[3] = ff; hi.val[3] = ff;
        vst4q_u8((u8*)(dst + 2 * i), lo);
        vst4q_u8((u8*)(dst + 2 * i + 16), hi);
    }
}

// 2x: WriteLine and DoubleLine in one pass (each pixel twice, on both rows)
template<int mode>
static void WriteDoubleNeon(u32* dst, const u32* src, u32 factor)
{
    uint8x8_t f = vdup_n_u8((u8)factor);
    const uint8x16_t ff = vdupq_n_u8(0xFF);
    for (int i = 0; i < 256; i += 16)
    {
        uint8x16x4_t s = vld4q_u8((const u8*)(src + i));
        uint8x16_t r = s.val[0], g = s.val[1], b = s.val[2];
        if (mode)
        {
            r = Bright6<mode>(r, f); g = Bright6<mode>(g, f); b = Bright6<mode>(b, f);
        }
        r = Expand6(r); g = Expand6(g); b = Expand6(b);
        uint8x16x4_t lo, hi;
        lo.val[0] = vzip1q_u8(b, b); hi.val[0] = vzip2q_u8(b, b);
        lo.val[1] = vzip1q_u8(g, g); hi.val[1] = vzip2q_u8(g, g);
        lo.val[2] = vzip1q_u8(r, r); hi.val[2] = vzip2q_u8(r, r);
        lo.val[3] = ff; hi.val[3] = ff;
        vst4q_u8((u8*)(dst + 2 * i), lo);
        vst4q_u8((u8*)(dst + 2 * i + 16), hi);
        vst4q_u8((u8*)(dst + 512 + 2 * i), lo);
        vst4q_u8((u8*)(dst + 512 + 2 * i + 16), hi);
    }
}

static void WriteZip(u32* dst, const u32* even, const u32* odd, u16 brightness)
{
    u32 mode = brightness >> 14;
    u32 factor = brightness & 0x1F;
    if (factor > 16) factor = 16;
    if (mode == 1 && factor)      WriteZipNeon<1>(dst, even, odd, factor);
    else if (mode == 2 && factor) WriteZipNeon<2>(dst, even, odd, factor);
    else                          WriteZipNeon<0>(dst, even, odd, 0);
}

static void WriteDouble(u32* dst, const u32* src, u16 brightness)
{
    u32 mode = brightness >> 14;
    u32 factor = brightness & 0x1F;
    if (factor > 16) factor = 16;
    if (mode == 1 && factor)      WriteDoubleNeon<1>(dst, src, factor);
    else if (mode == 2 && factor) WriteDoubleNeon<2>(dst, src, factor);
    else                          WriteDoubleNeon<0>(dst, src, 0);
}

// ---- 3x (render.scale=3, experimental): a DS line is three rows of 768 pixels ----

// 16 pixels' expanded channel planes as four vectors of BGRA pixels (what vst4q_u8 of b, g, r, 0xFF stores)
static inline uint32x4x4_t Pixels16(uint8x16_t r, uint8x16_t g, uint8x16_t b)
{
    const uint8x16_t ff = vdupq_n_u8(0xFF);
    uint16x8_t bglo = vreinterpretq_u16_u8(vzip1q_u8(b, g)), bghi = vreinterpretq_u16_u8(vzip2q_u8(b, g));
    uint16x8_t rflo = vreinterpretq_u16_u8(vzip1q_u8(r, ff)), rfhi = vreinterpretq_u16_u8(vzip2q_u8(r, ff));
    uint32x4x4_t o;
    o.val[0] = vreinterpretq_u32_u16(vzip1q_u16(bglo, rflo));
    o.val[1] = vreinterpretq_u32_u16(vzip2q_u16(bglo, rflo));
    o.val[2] = vreinterpretq_u32_u16(vzip1q_u16(bghi, rfhi));
    o.val[3] = vreinterpretq_u32_u16(vzip2q_u16(bghi, rfhi));
    return o;
}

template<int mode>
static inline uint32x4x4_t Load16(const u32* src, uint8x8_t f)
{
    uint8x16x4_t s = vld4q_u8((const u8*)src);
    uint8x16_t r = s.val[0], g = s.val[1], b = s.val[2];
    if (mode)
    {
        r = Bright6<mode>(r, f); g = Bright6<mode>(g, f); b = Bright6<mode>(b, f);
    }
    return Pixels16(Expand6(r), Expand6(g), Expand6(b));
}

// WriteLine of N 256-pixel lines (N = 3, 4: pixels Nk .. Nk + N - 1 of a row of 256 N) and the row from them
template<int mode, int N>
static void WriteZipNNeon(u32* dst, const u32* const* src, u32 factor)
{
    uint8x8_t f = vdup_n_u8((u8)factor);
    for (int i = 0; i < 256; i += 16)
    {
        uint32x4x4_t p[N];
        for (int n = 0; n < N; n++) p[n] = Load16<mode>(src[n] + i, f);
        for (int k = 0; k < 4; k++)
        {
            if (N == 3)
            {
                uint32x4x3_t z = {{ p[0].val[k], p[1].val[k], p[2].val[k] }};
                vst3q_u32(dst + 3 * i + 12 * k, z);
            }
            else
            {
                uint32x4x4_t z = {{ p[0].val[k], p[1].val[k], p[2].val[k], p[N - 1].val[k] }};
                vst4q_u32(dst + 4 * i + 16 * k, z);
            }
        }
    }
}

// WriteLine with each pixel N times on N rows of 256 N
template<int mode, int N>
static void WriteRepNNeon(u32* dst, const u32* src, u32 factor)
{
    uint8x8_t f = vdup_n_u8((u8)factor);
    for (int i = 0; i < 256; i += 16)
    {
        uint32x4x4_t p = Load16<mode>(src + i, f);
        for (int k = 0; k < 4; k++)
            for (int r = 0; r < N; r++)
            {
                if (N == 3)
                {
                    uint32x4x3_t z = {{ p.val[k], p.val[k], p.val[k] }};
                    vst3q_u32(dst + 768 * r + 3 * i + 12 * k, z);
                }
                else
                {
                    uint32x4x4_t z = {{ p.val[k], p.val[k], p.val[k], p.val[k] }};
                    vst4q_u32(dst + 1024 * r + 4 * i + 16 * k, z);
                }
            }
    }
}

template<int N>
static void WriteZipN(u32* dst, const u32* const* src, u16 brightness)
{
    u32 mode = brightness >> 14;
    u32 factor = brightness & 0x1F;
    if (factor > 16) factor = 16;
    if (mode == 1 && factor)      WriteZipNNeon<1, N>(dst, src, factor);
    else if (mode == 2 && factor) WriteZipNNeon<2, N>(dst, src, factor);
    else                          WriteZipNNeon<0, N>(dst, src, 0);
}

template<int N>
static void WriteRepN(u32* dst, const u32* src, u16 brightness)
{
    u32 mode = brightness >> 14;
    u32 factor = brightness & 0x1F;
    if (factor > 16) factor = 16;
    if (mode == 1 && factor)      WriteRepNNeon<1, N>(dst, src, factor);
    else if (mode == 2 && factor) WriteRepNNeon<2, N>(dst, src, factor);
    else                          WriteRepNNeon<0, N>(dst, src, 0);
}

// kms.grid_cpu at 4x: as Load16, the 6-bit channels looked up in a grid table (Grid6[c]) instead of Expand6
template<int mode>
static inline uint32x4x4_t Load16G(const u32* src, uint8x8_t f, const uint8x16x4_t& t)
{
    uint8x16x4_t s = vld4q_u8((const u8*)src);
    uint8x16_t r = s.val[0], g = s.val[1], b = s.val[2];
    if (mode)
    {
        r = Bright6<mode>(r, f); g = Bright6<mode>(g, f); b = Bright6<mode>(b, f);
    }
    return Pixels16(vqtbl4q_u8(t, r), vqtbl4q_u8(t, g), vqtbl4q_u8(t, b));
}
// WriteZipNNeon<mode, 4> with the grid: row `line` (the cell's last row) all grid line, else pixel 3 of each 4
template<int mode>
static void WriteZip4GNeon(u32* dst, const u32* const* src, u32 factor, bool line)
{
    uint8x8_t f = vdup_n_u8((u8)factor);
    const uint8x16x4_t tc = vld1q_u8_x4(Grid6[line ? 1 : 0]), tl = vld1q_u8_x4(Grid6[1]);
    for (int i = 0; i < 256; i += 16)
    {
        uint32x4x4_t p[4];
        for (int n = 0; n < 3; n++) p[n] = Load16G<mode>(src[n] + i, f, tc);
        p[3] = Load16G<mode>(src[3] + i, f, tl);
        for (int k = 0; k < 4; k++)
        {
            uint32x4x4_t z = {{ p[0].val[k], p[1].val[k], p[2].val[k], p[3].val[k] }};
            vst4q_u32(dst + 4 * i + 16 * k, z);
        }
    }
}
// WriteRepNNeon<mode, 4> with the grid
template<int mode>
static void WriteRep4GNeon(u32* dst, const u32* src, u32 factor)
{
    uint8x8_t f = vdup_n_u8((u8)factor);
    const uint8x16x4_t tc = vld1q_u8_x4(Grid6[0]), tl = vld1q_u8_x4(Grid6[1]);
    for (int i = 0; i < 256; i += 16)
    {
        const uint32x4x4_t c = Load16G<mode>(src + i, f, tc), l = Load16G<mode>(src + i, f, tl);
        for (int k = 0; k < 4; k++)
        {
            uint32x4x4_t z = {{ c.val[k], c.val[k], c.val[k], l.val[k] }};
            for (int r = 0; r < 3; r++) vst4q_u32(dst + 1024 * r + 4 * i + 16 * k, z);
            uint32x4x4_t w = {{ l.val[k], l.val[k], l.val[k], l.val[k] }};
            vst4q_u32(dst + 1024 * 3 + 4 * i + 16 * k, w);
        }
    }
}
// kms.rgb565 with the grid: Load16G's bytes packed (as Pack565 packs the 32-bit output: r8 & 0xF8, g8 >> 2, b8 >> 3)
template<int mode>
static inline uint16x8x2_t Load16GP(const u32* src, uint8x8_t f, const uint8x16x4_t& t)
{
    uint8x16x4_t s = vld4q_u8((const u8*)src);
    uint8x16_t r = s.val[0], g = s.val[1], b = s.val[2];
    if (mode)
    {
        r = Bright6<mode>(r, f); g = Bright6<mode>(g, f); b = Bright6<mode>(b, f);
    }
    r = vqtbl4q_u8(t, r); g = vqtbl4q_u8(t, g); b = vqtbl4q_u8(t, b);
    const uint8x16_t lo = vorrq_u8(vshlq_n_u8(vshrq_n_u8(g, 2), 5), vshrq_n_u8(b, 3));
    const uint8x16_t hi = vorrq_u8(vandq_u8(r, vdupq_n_u8(0xF8)), vshrq_n_u8(g, 5));
    uint16x8x2_t o;
    o.val[0] = vreinterpretq_u16_u8(vzip1q_u8(lo, hi));
    o.val[1] = vreinterpretq_u16_u8(vzip2q_u8(lo, hi));
    return o;
}
template<int mode>
static void WriteZip4GPNeon(u16* dst, const u32* const* src, u32 factor, bool line)
{
    uint8x8_t f = vdup_n_u8((u8)factor);
    const uint8x16x4_t tc = vld1q_u8_x4(Grid6[line ? 1 : 0]), tl = vld1q_u8_x4(Grid6[1]);
    for (int i = 0; i < 256; i += 16)
    {
        uint16x8x2_t p[4];
        for (int n = 0; n < 3; n++) p[n] = Load16GP<mode>(src[n] + i, f, tc);
        p[3] = Load16GP<mode>(src[3] + i, f, tl);
        for (int h = 0; h < 2; h++)
        {
            uint16x8x4_t z = {{ p[0].val[h], p[1].val[h], p[2].val[h], p[3].val[h] }};
            vst4q_u16(dst + 4 * i + 32 * h, z);
        }
    }
}
template<int mode>
static void WriteRep4GPNeon(u16* dst, const u32* src, u32 factor)
{
    uint8x8_t f = vdup_n_u8((u8)factor);
    const uint8x16x4_t tc = vld1q_u8_x4(Grid6[0]), tl = vld1q_u8_x4(Grid6[1]);
    for (int i = 0; i < 256; i += 16)
    {
        const uint16x8x2_t c = Load16GP<mode>(src + i, f, tc), l = Load16GP<mode>(src + i, f, tl);
        for (int h = 0; h < 2; h++)
        {
            uint16x8x4_t z = {{ c.val[h], c.val[h], c.val[h], l.val[h] }};
            for (int r = 0; r < 3; r++) vst4q_u16(dst + 1024 * r + 4 * i + 32 * h, z);
            uint16x8x4_t w = {{ l.val[h], l.val[h], l.val[h], l.val[h] }};
            vst4q_u16(dst + 1024 * 3 + 4 * i + 32 * h, w);
        }
    }
}
static void WriteZip4GP(u16* dst, const u32* const* src, u16 brightness, bool line)
{
    u32 mode = brightness >> 14, factor = brightness & 0x1F;
    if (factor > 16) factor = 16;
    if (mode == 1 && factor)      WriteZip4GPNeon<1>(dst, src, factor, line);
    else if (mode == 2 && factor) WriteZip4GPNeon<2>(dst, src, factor, line);
    else                          WriteZip4GPNeon<0>(dst, src, 0, line);
}
static void WriteRep4GP(u16* dst, const u32* src, u16 brightness)
{
    u32 mode = brightness >> 14, factor = brightness & 0x1F;
    if (factor > 16) factor = 16;
    if (mode == 1 && factor)      WriteRep4GPNeon<1>(dst, src, factor);
    else if (mode == 2 && factor) WriteRep4GPNeon<2>(dst, src, factor);
    else                          WriteRep4GPNeon<0>(dst, src, 0);
}
static void WriteZip4G(u32* dst, const u32* const* src, u16 brightness, bool line)
{
    u32 mode = brightness >> 14;
    u32 factor = brightness & 0x1F;
    if (factor > 16) factor = 16;
    if (mode == 1 && factor)      WriteZip4GNeon<1>(dst, src, factor, line);
    else if (mode == 2 && factor) WriteZip4GNeon<2>(dst, src, factor, line);
    else                          WriteZip4GNeon<0>(dst, src, 0, line);
}
static void WriteRep4G(u32* dst, const u32* src, u16 brightness)
{
    u32 mode = brightness >> 14;
    u32 factor = brightness & 0x1F;
    if (factor > 16) factor = 16;
    if (mode == 1 && factor)      WriteRep4GNeon<1>(dst, src, factor);
    else if (mode == 2 && factor) WriteRep4GNeon<2>(dst, src, factor);
    else                          WriteRep4GNeon<0>(dst, src, 0);
}

// ---- kms.rgb565 at 4x: the same writers, RGB565 out ----
// 16 pixels' 6-bit channel planes as RGB565: red and blue truncated to 5 bits (c >> 1), green whole. A 2D colour's
// red and blue are 5 bits shifted up (Conv15, Planes15: the low bit 0), so they come back exactly; the 3D layer's and
// master brightness's lowest red/blue bit is dropped (the same as packing the 32-bit output's bytes: r8 >> 3 = c >> 1,
// g8 >> 2 = c, Pack565). Rounding instead would need a saturation and moves those odd levels up instead of down: no
// more exact, and the two directions are the same distance from the 6-bit level (+-4 of 255)
static inline uint16x8x2_t Pack16(uint8x16_t r, uint8x16_t g, uint8x16_t b)
{
    const uint8x16_t m = vdupq_n_u8(0x3F);
    r = vandq_u8(r, m); g = vandq_u8(g, m); b = vandq_u8(b, m);
    const uint8x16_t lo = vorrq_u8(vshrq_n_u8(b, 1), vshlq_n_u8(g, 5));                 // ggg bbbbb
    const uint8x16_t hi = vsliq_n_u8(vshrq_n_u8(g, 3), vshrq_n_u8(r, 1), 3);           // rrrrr ggg
    uint16x8x2_t o;
    o.val[0] = vreinterpretq_u16_u8(vzip1q_u8(lo, hi));
    o.val[1] = vreinterpretq_u16_u8(vzip2q_u8(lo, hi));
    return o;
}

template<int mode>
static inline uint16x8x2_t Load16P(const u32* src, uint8x8_t f)
{
    uint8x16x4_t s = vld4q_u8((const u8*)src);
    uint8x16_t r = s.val[0], g = s.val[1], b = s.val[2];
    if (mode)
    {
        r = Bright6<mode>(r, f); g = Bright6<mode>(g, f); b = Bright6<mode>(b, f);
    }
    return Pack16(r, g, b);
}

// WriteZipNNeon<mode, 4> to RGB565: a row of 1024 from pixels 4k .. 4k + 3 (src[0..3])
template<int mode>
static void WriteZip4PNeon(u16* dst, const u32* const* src, u32 factor)
{
    uint8x8_t f = vdup_n_u8((u8)factor);
    for (int i = 0; i < 256; i += 16)
    {
        uint16x8x2_t p[4];
        for (int n = 0; n < 4; n++) p[n] = Load16P<mode>(src[n] + i, f);
        for (int h = 0; h < 2; h++)
        {
            uint16x8x4_t z = {{ p[0].val[h], p[1].val[h], p[2].val[h], p[3].val[h] }};
            vst4q_u16(dst + 4 * i + 32 * h, z);
        }
    }
}

// WriteRepNNeon<mode, 4> to RGB565: each pixel 4 times on 4 rows of 1024
template<int mode>
static void WriteRep4PNeon(u16* dst, const u32* src, u32 factor)
{
    uint8x8_t f = vdup_n_u8((u8)factor);
    for (int i = 0; i < 256; i += 16)
    {
        const uint16x8x2_t p = Load16P<mode>(src + i, f);
        for (int h = 0; h < 2; h++)
        {
            uint16x8x4_t z = {{ p.val[h], p.val[h], p.val[h], p.val[h] }};
            for (int r = 0; r < 4; r++) vst4q_u16(dst + 1024 * r + 4 * i + 32 * h, z);
        }
    }
}

// the same at 3x (render.scale 3): a row of 768 from pixels 3k .. 3k + 2, and each pixel 3 times on 3 rows of 768
template<int mode>
static void WriteZip3PNeon(u16* dst, const u32* const* src, u32 factor)
{
    uint8x8_t f = vdup_n_u8((u8)factor);
    for (int i = 0; i < 256; i += 16)
    {
        uint16x8x2_t p[3];
        for (int n = 0; n < 3; n++) p[n] = Load16P<mode>(src[n] + i, f);
        for (int h = 0; h < 2; h++)
        {
            uint16x8x3_t z = {{ p[0].val[h], p[1].val[h], p[2].val[h] }};
            vst3q_u16(dst + 3 * i + 24 * h, z);
        }
    }
}
template<int mode>
static void WriteRep3PNeon(u16* dst, const u32* src, u32 factor)
{
    uint8x8_t f = vdup_n_u8((u8)factor);
    for (int i = 0; i < 256; i += 16)
    {
        const uint16x8x2_t p = Load16P<mode>(src + i, f);
        for (int h = 0; h < 2; h++)
        {
            uint16x8x3_t z = {{ p.val[h], p.val[h], p.val[h] }};
            for (int r = 0; r < 3; r++) vst3q_u16(dst + 768 * r + 3 * i + 24 * h, z);
        }
    }
}
// 2x (render.scale 2): a row of 512 from even/odd pixels, and each pixel twice on 2 rows of 512
template<int mode>
static void WriteZip2PNeon(u16* dst, const u32* even, const u32* odd, u32 factor)
{
    uint8x8_t f = vdup_n_u8((u8)factor);
    for (int i = 0; i < 256; i += 16)
    {
        const uint16x8x2_t e = Load16P<mode>(even + i, f), o = Load16P<mode>(odd + i, f);
        for (int h = 0; h < 2; h++)
        {
            uint16x8x2_t z = {{ e.val[h], o.val[h] }};
            vst2q_u16(dst + 2 * i + 16 * h, z);
        }
    }
}
template<int mode>
static void WriteDouble2PNeon(u16* dst, const u32* src, u32 factor)
{
    uint8x8_t f = vdup_n_u8((u8)factor);
    for (int i = 0; i < 256; i += 16)
    {
        const uint16x8x2_t p = Load16P<mode>(src + i, f);
        for (int h = 0; h < 2; h++)
        {
            uint16x8x2_t z = {{ p.val[h], p.val[h] }};
            vst2q_u16(dst + 2 * i + 16 * h, z);
            vst2q_u16(dst + 512 + 2 * i + 16 * h, z);
        }
    }
}
static void WriteZip2P(u16* dst, const u32* even, const u32* odd, u16 brightness)
{
    u32 mode = brightness >> 14;
    u32 factor = brightness & 0x1F;
    if (factor > 16) factor = 16;
    if (mode == 1 && factor)      WriteZip2PNeon<1>(dst, even, odd, factor);
    else if (mode == 2 && factor) WriteZip2PNeon<2>(dst, even, odd, factor);
    else                          WriteZip2PNeon<0>(dst, even, odd, 0);
}
static void WriteDouble2P(u16* dst, const u32* src, u16 brightness)
{
    u32 mode = brightness >> 14;
    u32 factor = brightness & 0x1F;
    if (factor > 16) factor = 16;
    if (mode == 1 && factor)      WriteDouble2PNeon<1>(dst, src, factor);
    else if (mode == 2 && factor) WriteDouble2PNeon<2>(dst, src, factor);
    else                          WriteDouble2PNeon<0>(dst, src, 0);
}

static void WriteZip3P(u16* dst, const u32* const* src, u16 brightness)
{
    u32 mode = brightness >> 14;
    u32 factor = brightness & 0x1F;
    if (factor > 16) factor = 16;
    if (mode == 1 && factor)      WriteZip3PNeon<1>(dst, src, factor);
    else if (mode == 2 && factor) WriteZip3PNeon<2>(dst, src, factor);
    else                          WriteZip3PNeon<0>(dst, src, 0);
}
static void WriteRep3P(u16* dst, const u32* src, u16 brightness)
{
    u32 mode = brightness >> 14;
    u32 factor = brightness & 0x1F;
    if (factor > 16) factor = 16;
    if (mode == 1 && factor)      WriteRep3PNeon<1>(dst, src, factor);
    else if (mode == 2 && factor) WriteRep3PNeon<2>(dst, src, factor);
    else                          WriteRep3PNeon<0>(dst, src, 0);
}

static void WriteZip4P(u16* dst, const u32* const* src, u16 brightness)
{
    u32 mode = brightness >> 14;
    u32 factor = brightness & 0x1F;
    if (factor > 16) factor = 16;
    if (mode == 1 && factor)      WriteZip4PNeon<1>(dst, src, factor);
    else if (mode == 2 && factor) WriteZip4PNeon<2>(dst, src, factor);
    else                          WriteZip4PNeon<0>(dst, src, 0);
}
static void WriteRep4P(u16* dst, const u32* src, u16 brightness)
{
    u32 mode = brightness >> 14;
    u32 factor = brightness & 0x1F;
    if (factor > 16) factor = 16;
    if (mode == 1 && factor)      WriteRep4PNeon<1>(dst, src, factor);
    else if (mode == 2 && factor) WriteRep4PNeon<2>(dst, src, factor);
    else                          WriteRep4PNeon<0>(dst, src, 0);
}

// kms.grid_cpu's check when it is turned on: the NEON grid writers give, byte for byte, the ungridded writers' output
// with the tables applied to each byte by place (GridPx: the tables as shader_grid4_lut proved them against the GPU),
// for every 6-bit level in every channel and lane, with and without master brightness. False: the grid stays off
static bool Grid4SelfTest()
{
    alignas(16) static u32 src[4][256], a[4 * 1024], b[4 * 1024];
    const u32* sp[4] = {src[0], src[1], src[2], src[3]};
    u32 seed = 12345;
    const u16 bright[3] = {0, 0x4008, 0x8005};
    for (int round = 0; round < 8; round++)
    {
        for (int n = 0; n < 4; n++)
            for (int i = 0; i < 256; i++)
            {
                seed = seed * 1103515245u + 12345u;
                const u32 v = (u32)(i + 64 * round + 16 * n) & 63;   // (every level in every lane and line)
                src[n][i] = v | ((v * 5 + 7) & 63) << 8 | ((v * 11 + 3) & 63) << 16 | (seed >> 8 & 0xFF) << 24;
            }
        for (u16 br : bright)
        {
            const bool g = Grid4;
            for (int r = 0; r < 4; r++)
            {
                Grid4 = false;
                WriteZipN<4>(a + 1024 * r, sp, br);
                for (int x = 0; x < 1024; x++) a[1024 * r + x] = GridPx(a[1024 * r + x], r == 3 || (x & 3) == 3);
                Grid4 = g;
                WriteZip4G(b + 1024 * r, sp, br, r == 3);
            }
            if (memcmp(a, b, sizeof a)) return false;
            WriteRepN<4>(a, src[round & 3], br);
            for (int y = 0; y < 4; y++)
                for (int x = 0; x < 1024; x++) a[1024 * y + x] = GridPx(a[1024 * y + x], y == 3 || (x & 3) == 3);
            WriteRep4G(b, src[round & 3], br);
            if (memcmp(a, b, sizeof a)) return false;
        }
    }
    return true;
}

// kms.rgb565's check when it is turned on: the RGB565 writers give the 32-bit writers' output packed (Pack565), for
// every 6-bit level in every channel, lane and line, with junk in the channels' top bits and the flag byte, in every
// master brightness mode at several factors. False: the output stays 32-bit
static bool Rgb565SelfTest()
{
    alignas(16) static u32 src[4][256], a[4 * 1024];
    alignas(16) static u16 b[4 * 1024], c[4 * 1024];
    const u32* sp[4] = {src[0], src[1], src[2], src[3]};
    const bool g = Grid4;
    Grid4 = false;
    bool ok = true;
    u32 seed = 54321;
    for (int round = 0; round < 8 && ok; round++)
    {
        for (int n = 0; n < 4; n++)
            for (int i = 0; i < 256; i++)
            {
                seed = seed * 1103515245u + 12345u;
                const u32 v = (u32)(i + 64 * round + 16 * n) & 63;
                const u32 junk = round & 1 ? (seed >> 4 & 0xC0C0C0) : 0;
                src[n][i] = (v | ((v * 5 + 7) & 63) << 8 | ((v * 11 + 3) & 63) << 16 | junk) | (seed >> 8 & 0xFF) << 24;
            }
        for (u32 mode = 0; mode < 4 && ok; mode++)
            for (u32 f : {0u, 1u, 7u, 8u, 15u, 16u, 31u})
            {
                const u16 br = (u16)(mode << 14 | f);
                for (int r = 0; r < 4; r++)
                {
                    WriteZipN<4>(a + 1024 * r, sp, br);
                    WriteZip4P(b + 1024 * r, sp, br);
                }
                PackRow565(c, a, 4 * 1024);
                if (memcmp(b, c, sizeof b)) { ok = false; break; }
                WriteRepN<4>(a, src[round & 3], br);
                WriteRep4P(b, src[round & 3], br);
                PackRow565(c, a, 4 * 1024);
                if (memcmp(b, c, sizeof b)) { ok = false; break; }
                for (int r = 0; r < 3; r++)   // (3x)
                {
                    WriteZipN<3>(a + 768 * r, sp + (r & 1), br);
                    WriteZip3P(b + 768 * r, sp + (r & 1), br);
                }
                PackRow565(c, a, 3 * 768);
                if (memcmp(b, c, 3 * 768 * sizeof(u16))) { ok = false; break; }
                WriteZip(a, src[0], src[1], br); WriteZip(a + 512, src[2], src[3], br);   // (2x)
                WriteZip2P(b, src[0], src[1], br); WriteZip2P(b + 512, src[2], src[3], br);
                PackRow565(c, a, 1024);
                if (memcmp(b, c, 1024 * sizeof(u16))) { ok = false; break; }
                WriteDouble(a, src[round & 3], br);
                WriteDouble2P(b, src[round & 3], br);
                PackRow565(c, a, 1024);
                if (memcmp(b, c, 1024 * sizeof(u16))) { ok = false; break; }
                WriteRepN<3>(a, src[round & 3], br);
                WriteRep3P(b, src[round & 3], br);
                PackRow565(c, a, 3 * 768);
                if (memcmp(b, c, 3 * 768 * sizeof(u16))) { ok = false; break; }
            }
    }
    // the grid's RGB565 writers against the 32-bit grid writers packed (with the tables there are now)
    for (int round = 0; round < 2 && ok; round++)
        for (u32 mode = 0; mode < 4 && ok; mode++)
            for (u32 f : {0u, 8u, 16u})
            {
                const u16 br = (u16)(mode << 14 | f);
                for (int r = 0; r < 4; r++)
                {
                    WriteZip4G(a + 1024 * r, sp, br, r == 3);
                    WriteZip4GP(b + 1024 * r, sp, br, r == 3);
                }
                PackRow565(c, a, 4 * 1024);
                if (memcmp(b, c, sizeof b)) { ok = false; break; }
                WriteRep4G(a, src[round], br);
                WriteRep4GP(b, src[round], br);
                PackRow565(c, a, 4 * 1024);
                if (memcmp(b, c, sizeof b)) { ok = false; break; }
            }
    Grid4 = g;
    return ok;
}

// display modes 2 and 3: the conversion to the 18-bit format fused with WriteLine
static void OutputDisplayNeon(u32* dst, const u16* display, u16 brightness)
{
    u32 mode = brightness >> 14;
    u32 factor = brightness & 0x1F;
    if (factor > 16) factor = 16;
    if (mode == 1 && factor)      OutputDisplayNeonT<1>(dst, display, factor);
    else if (mode == 2 && factor) OutputDisplayNeonT<2>(dst, display, factor);
    else                          OutputDisplayNeonT<0>(dst, display, 0);
}
#else
static bool Grid4SelfTest() { return true; }   // (the portable paths apply the tables byte by byte: GridPx)
static bool Rgb565SelfTest() { return true; }  // (the portable paths pack the 32-bit output: Pack565)
#endif

// master brightness and colour expansion in one pass
void BananaRenderer::WriteLine(u32* dst, const u32* src, u16 brightness)
{
    u32 mode = brightness >> 14;
    u32 factor = brightness & 0x1F;
    if (factor > 16) factor = 16;

#if defined(__aarch64__) && !defined(BANANA_NO_SIMD)
    if (Banana2DFast)
    {
        if (mode == 1 && factor)      WriteLineNeon<1>(dst, src, factor);
        else if (mode == 2 && factor) WriteLineNeon<2>(dst, src, factor);
        else                          WriteLineNeon<0>(dst, src, 0);
        return;
    }
#endif

    if (mode == 1 && factor)
    {
        for (int i = 0; i < 256; i++)
            dst[i] = Expand(ColorBrightnessUp(src[i], factor, 0x0));
    }
    else if (mode == 2 && factor)
    {
        for (int i = 0; i < 256; i++)
            dst[i] = Expand(ColorBrightnessDown(src[i], factor, 0xF));
    }
    else
    {
        for (int i = 0; i < 256; i++)
            dst[i] = Expand(src[i]);
    }
}

// display: unit A's VRAM display line (mode 2; null when the bank isn't mapped to LCDC) or display FIFO line (mode 3)
void BananaRenderer::OutputLineA(u32* dst, u32 dispcnt, u16 brightness, const u16* display)
{
    switch ((dispcnt >> 16) & 0x3)
    {
    case 0: // screen off: white, no master brightness
        FillLine(dst, 0xFFFFFFFF);
        return;

    case 1: // regular display
        WriteLine(dst, Output2D[0], brightness);
        return;

    case 2: // VRAM display
    case 3: // FIFO display
        {
#if defined(__aarch64__) && !defined(BANANA_NO_SIMD)
            if (Banana2DFast && display)
            {
                OutputDisplayNeon(dst, display, brightness);
                return;
            }
#endif
            alignas(16) u32 tmp[256];
            if (display)
            {
                for (int i = 0; i < 256; i++)
                {
                    u16 color = display[i];
                    u32 r = (color & 0x001F) << 1;
                    u32 g = (color & 0x03E0) >> 4;
                    u32 b = (color & 0x7C00) >> 9;
                    tmp[i] = r | (g << 8) | (b << 16);
                }
            }
            else
                memset(tmp, 0, sizeof(tmp));
            WriteLine(dst, tmp, brightness);
        }
        return;
    }
}

void BananaRenderer::OutputLineB(u32* dst, u32 dispcnt, u16 brightness, const u32* src)
{
    if (!((dispcnt >> 16) & 0x1))
    {
        FillLine(dst, 0xFFFFFFFF);
        return;
    }
    WriteLine(dst, src ? src : Output2D[1], brightness);
}

// ---- 2x: a DS line is two framebuffer rows of 512 pixels ----

// a 256-pixel line with each pixel twice, on both rows
static void DoubleLine(u32* dst, const u32* src)
{
#if defined(__aarch64__) && !defined(BANANA_NO_SIMD)
    for (int i = 0; i < 256; i += 4)
    {
        uint32x4_t v = vld1q_u32(src + i);
        uint32x4x2_t z = {{ v, v }};
        vst2q_u32(dst + 2 * i, z);
        vst2q_u32(dst + 512 + 2 * i, z);
    }
#else
    for (int i = 0; i < 256; i++)
        dst[2 * i] = dst[2 * i + 1] = dst[512 + 2 * i] = dst[512 + 2 * i + 1] = src[i];
#endif
}

// a 512-pixel row from its even and odd pixels
static void ZipLine(u32* dst, const u32* even, const u32* odd)
{
#if defined(__aarch64__) && !defined(BANANA_NO_SIMD)
    for (int i = 0; i < 256; i += 4)
    {
        uint32x4x2_t z = {{ vld1q_u32(even + i), vld1q_u32(odd + i) }};
        vst2q_u32(dst + 2 * i, z);
    }
#else
    for (int i = 0; i < 256; i++)
    {
        dst[2 * i] = even[i];
        dst[2 * i + 1] = odd[i];
    }
#endif
}

// 3x, 4x: a 256-pixel line with each pixel n times, on n rows of 256 n
static void RepLine(u32* dst, const u32* src, int n)
{
    if (n == 4 && Grid4)   // kms.grid_cpu
    {
        for (int i = 0; i < 256; i++)
        {
            const u32 c = GridPx(src[i], 0), l = GridPx(src[i], 1);
            for (int r = 0; r < 4; r++)
                for (int k = 0; k < 4; k++) dst[1024 * r + 4 * i + k] = (r == 3 || k == 3) ? l : c;
        }
        return;
    }
    for (int i = 0; i < 256; i++)
        for (int r = 0; r < n; r++)
            for (int c = 0; c < n; c++)
                dst[256 * n * r + n * i + c] = src[i];
}

// 3x, 4x: a row of 256 n pixels from its pixels nk + c (src[c])
static void ZipNLine(u32* dst, const u32* const* src, int n, bool line = false)
{
    if (n == 4 && Grid4)   // kms.grid_cpu (line: the cell's last row)
    {
        for (int i = 0; i < 256; i++)
            for (int c = 0; c < 4; c++) dst[4 * i + c] = GridPx(src[c][i], line || c == 3 ? 1 : 0);
        return;
    }
    for (int i = 0; i < 256; i++)
        for (int c = 0; c < n; c++)
            dst[n * i + c] = src[c][i];
}

// render.scale 5..15: EmitAN's generic path (each quarter through WriteLine, then zipped into the Sc rows)
void BananaRenderer::EmitANBig(u32* dst, u32 dispcnt, u16 brightness, const u16* display)
{
    auto& a = static_cast<BananaRenderer2D&>(*Rend2D_A);
    const int w = 256 * Sc;
    alignas(16) u32 q0[256];
    OutputLineA(q0, dispcnt, brightness, display);
    if (((dispcnt >> 16) & 0x3) != 1 || a.HiLines == 1)
    {
        RepLine(dst, q0, Sc);
        return;
    }
    static thread_local std::unique_ptr<u32[]> qs;   // (the 2D thread's or the emulator's: 15 * 15 lines of 256)
    if (!qs) qs.reset(new u32[15 * 15 * 256]);
    const u32* src[15 * 15];
    src[0] = q0;
    for (int k = 1; k < NQ; k++)
    {
        WriteLine(&qs[(size_t)k * 256], a.HiQ(k - 1), brightness);
        src[k] = &qs[(size_t)k * 256];
    }
    for (int r = 0; r < Sc; r++)
        ZipNLine(dst + w * r, src + Sc * r, Sc, r == Sc - 1);
}

// unit A's line at 3x or 4x: its Sc * Sc composited quarters (HiLines NQ), else each pixel repeated
void BananaRenderer::EmitAN(u32* dst, u32 dispcnt, u16 brightness, const u16* display)
{
    if (Sc > 4)
    {
        EmitANBig(dst, dispcnt, brightness, display);
        return;
    }
    auto& a = static_cast<BananaRenderer2D&>(*Rend2D_A);
    const int w = 256 * Sc;
#if defined(__aarch64__) && !defined(BANANA_NO_SIMD)
    if (Banana2DFast && ((dispcnt >> 16) & 0x3) == 1)
    {
        if (a.HiLines == 1)
        {
            if (Sc == 3) WriteRepN<3>(dst, Output2D[0], brightness);
            else if (Grid4) WriteRep4G(dst, Output2D[0], brightness);
            else         WriteRepN<4>(dst, Output2D[0], brightness);
            return;
        }
        const u32* src[16];
        src[0] = Output2D[0];
        for (int k = 1; k < NQ; k++) src[k] = a.HiOut[k - 1];
        for (int r = 0; r < Sc; r++)
        {
            if (Sc == 3) WriteZipN<3>(dst + w * r, src + 3 * r, brightness);
            else if (Grid4) WriteZip4G(dst + w * r, src + 4 * r, brightness, r == 3);
            else         WriteZipN<4>(dst + w * r, src + 4 * r, brightness);
        }
        return;
    }
#endif
    alignas(16) u32 q[16][256];
    OutputLineA(q[0], dispcnt, brightness, display);
    if (((dispcnt >> 16) & 0x3) != 1 || a.HiLines == 1)
    {
        RepLine(dst, q[0], Sc);
        return;
    }
    const u32* src[16];
    for (int k = 0; k < NQ; k++)
    {
        if (k) WriteLine(q[k], a.HiOut[k - 1], brightness);
        src[k] = q[k];
    }
    for (int r = 0; r < Sc; r++)
        ZipNLine(dst + w * r, src + Sc * r, Sc, r == Sc - 1);
}

// kms.rgb565 (p16, render.scale 4 only): dst takes RGB565 pixels: the NEON writers pack them directly, everything
// else is the 32-bit line packed (Pack565: the same pixels)
void BananaRenderer::EmitA(u32* dst, u32 dispcnt, u16 brightness, const u16* display, bool p16)
{
    if (!p16)
    {
        EmitA32(dst, dispcnt, brightness, display);
        return;
    }
    u16* d = (u16*)dst;
#if defined(__aarch64__) && !defined(BANANA_NO_SIMD)
    if (Banana2DFast && ((dispcnt >> 16) & 0x3) == 1 && Grid4 && Sc == 4)   // (kms.grid_cpu's grid, packed)
    {
        auto& a = static_cast<BananaRenderer2D&>(*Rend2D_A);
        if (a.HiLines == 1) { WriteRep4GP(d, Output2D[0], brightness); return; }
        const u32* src[16];
        src[0] = Output2D[0];
        for (int k = 1; k < 16; k++) src[k] = a.HiOut[k - 1];
        for (int r = 0; r < 4; r++) WriteZip4GP(d + 1024 * r, src + 4 * r, brightness, r == 3);
        return;
    }
    if (Banana2DFast && ((dispcnt >> 16) & 0x3) == 1 && !Grid4)
    {
        auto& a = static_cast<BananaRenderer2D&>(*Rend2D_A);
        if (Sc == 2)   // (2x: the four quarters as two zipped rows, or doubled)
        {
            if (a.HiLines == 1) WriteDouble2P(d, Output2D[0], brightness);
            else { WriteZip2P(d, Output2D[0], a.HiOut[0], brightness); WriteZip2P(d + 512, a.HiOut[1], a.HiOut[2], brightness); }
            return;
        }
        if (a.HiLines == 1)
        {
            if (Sc == 3) WriteRep3P(d, Output2D[0], brightness);
            else WriteRep4P(d, Output2D[0], brightness);
            return;
        }
        const u32* src[16];
        src[0] = Output2D[0];
        for (int k = 1; k < NQ; k++) src[k] = a.HiOut[k - 1];
        for (int r = 0; r < Sc; r++)
            if (Sc == 3) WriteZip3P(d + 768 * r, src + 3 * r, brightness);
            else WriteZip4P(d + 1024 * r, src + 4 * r, brightness);
        return;
    }
#endif
    alignas(16) u32 t[4 * 1024];
    EmitA32(t, dispcnt, brightness, display);
    PackRow565(d, t, 256 * NQ);
}

void BananaRenderer::EmitB(u32* dst, u32 dispcnt, u16 brightness, const u32* src, bool p16)
{
    if (!p16)
    {
        EmitB32(dst, dispcnt, brightness, src);
        return;
    }
    u16* d = (u16*)dst;
#if defined(__aarch64__) && !defined(BANANA_NO_SIMD)
    if (Banana2DFast && ((dispcnt >> 16) & 0x1) && Grid4 && Sc == 4)
    {
        WriteRep4GP(d, src ? src : Output2D[1], brightness);
        return;
    }
    if (Banana2DFast && ((dispcnt >> 16) & 0x1) && !Grid4)
    {
        if (Sc == 3) WriteRep3P(d, src ? src : Output2D[1], brightness);
        else if (Sc == 2) WriteDouble2P(d, src ? src : Output2D[1], brightness);
        else WriteRep4P(d, src ? src : Output2D[1], brightness);
        return;
    }
#endif
    alignas(16) u32 t[4 * 1024];
    EmitB32(t, dispcnt, brightness, src);
    PackRow565(d, t, 256 * NQ);
}

// unit A's line: at 2x its four composited quarters when the line showed the 3D layer (HiLines 4), else doubled
void BananaRenderer::EmitA32(u32* dst, u32 dispcnt, u16 brightness, const u16* display)
{
    if (!Quarter)
    {
        OutputLineA(dst, dispcnt, brightness, display);
        return;
    }
    if (Sc >= 3)
    {
        EmitAN(dst, dispcnt, brightness, display);
        return;
    }
    auto& a = static_cast<BananaRenderer2D&>(*Rend2D_A);
#if defined(__aarch64__) && !defined(BANANA_NO_SIMD)
    // (render.2d_fast: the output stage and the 2x rows in one pass: WriteZip, WriteDouble)
    if (Banana2DFast && ((dispcnt >> 16) & 0x3) == 1)
    {
        if (a.HiLines == 1)
            WriteDouble(dst, Output2D[0], brightness);
        else
        {
            WriteZip(dst, Output2D[0], a.HiOut[0], brightness);
            WriteZip(dst + 512, a.HiOut[1], a.HiOut[2], brightness);
        }
        return;
    }
#endif
    alignas(16) u32 q[4][256];
    OutputLineA(q[0], dispcnt, brightness, display);
    if (((dispcnt >> 16) & 0x3) != 1 || a.HiLines == 1)
    {
        DoubleLine(dst, q[0]);
        return;
    }
    for (int k = 1; k < 4; k++)
        WriteLine(q[k], a.HiOut[k - 1], brightness);
    ZipLine(dst, q[0], q[1]);
    ZipLine(dst + 512, q[2], q[3]);
}

void BananaRenderer::EmitB32(u32* dst, u32 dispcnt, u16 brightness, const u32* src)
{
    if (!Quarter)
    {
        OutputLineB(dst, dispcnt, brightness, src);
        return;
    }
    if (Sc > 4)   // (render.scale 5..15: each pixel Sc times on Sc rows)
    {
        alignas(16) u32 t[256];
        OutputLineB(t, dispcnt, brightness, src);
        RepLine(dst, t, Sc);
        return;
    }
#if defined(__aarch64__) && !defined(BANANA_NO_SIMD)
    if (Banana2DFast && ((dispcnt >> 16) & 0x1))
    {
        if (Sc == 3) WriteRepN<3>(dst, src ? src : Output2D[1], brightness);
        else if (Sc == 4 && Grid4) WriteRep4G(dst, src ? src : Output2D[1], brightness);
        else if (Sc == 4) WriteRepN<4>(dst, src ? src : Output2D[1], brightness);
        else WriteDouble(dst, src ? src : Output2D[1], brightness);
        return;
    }
#endif
    alignas(16) u32 t[256];
    OutputLineB(t, dispcnt, brightness, src);
    if (Sc >= 3) RepLine(dst, t, Sc);
    else DoubleLine(dst, t);
}

void BananaRenderer::Fill(u32* dst, u32 val, bool p16)
{
    if (p16 && Quarter && NQ == 16 && Grid4)   // kms.rgb565 with kms.grid_cpu: the 32-bit grid line, packed
    {
        alignas(16) u32 t[4 * 1024];
        Fill(t, val, false);
        PackRow565((u16*)dst, t, 4 * 1024);
        return;
    }
    if (p16)   // kms.rgb565 (3x, 4x): Sc rows of 256 * Sc
    {
        const u16 v = Pack565(val);
        u16* d = (u16*)dst;
        for (int i = 0; i < 256 * NQ; i++) d[i] = v;
        return;
    }
    if (Quarter && NQ == 16 && Grid4)   // kms.grid_cpu: a 4x line is 4 rows of 1024
    {
        const u32 c = GridPx(val, 0), l = GridPx(val, 1);
        for (int y = 0; y < 4; y++)
            for (int x = 0; x < 1024; x++) dst[1024 * y + x] = (y == 3 || (x & 3) == 3) ? l : c;
        return;
    }
    for (int k = 0; k < (Quarter ? NQ : 1); k++)
        FillLine(dst + 256 * k, val);
}

// the line unit A's display mode 2 or 3 shows, in GPU memory (null: none)
static const u16* DisplaySource(melonDS::GPU& gpu, u32 line)
{
    u32 dispcnt = gpu.GPU2D_A.DispCnt;
    switch ((dispcnt >> 16) & 0x3)
    {
    case 2:
        {
            u32 vrambank = (dispcnt >> 18) & 0x3;
            if (gpu.VRAMMap_LCDC & (1<<vrambank))
                return &((const u16*)gpu.VRAM[vrambank])[line * 256];
            return nullptr;
        }
    case 3:
        return gpu.DispFIFOBuffer;
    }
    return nullptr;
}

// a job's 3D quarters as unit A's drawing takes them (null without the hi-res 3D): job.Q3D up to 4x; at render.scale
// 5..15 the job keeps the N row pointers (NQJ), expanded into buf's N * N quarter pointers
const u32* const* BananaRenderer::JobQuarters(const Job& job, const u32** buf) const
{
    if (!Quarter) return nullptr;
    if (NQ <= 16) return job.Q3D;
    for (int q = 0; q < NQ; q++) buf[q] = job.Q3D[q / Sc] + (q % Sc) * 256;
    return buf;
}

void BananaRenderer::DrawScanline(u32 line)
{
    if (!Thread2D)
    {
        DrawScanlineInPlace(line);
        return;
    }

    FlushPending();

    // display capture writes unit A's lines back into VRAM at their time: unit A is drawn here and now (when the
    // capture reads them)
    SetAInPlace(CaptureNeedsA(GPU.VCount));

    Job& job = NewJob();
    u32* line3d;
    PrepareScanlineJob(job, line, line3d);
    job.OnlyB = AInPlace;
    // render.2d_merge: GPU::StartHBlank prepares the next sprite line right after this one (line < 191): that goes
    // into this job, which is handed over then. Not while display capture is on (capture's lines go as before)
    if (Merging && line < 191 && !AInPlace && !GPU.CaptureEnable)
    {
        Pending = true;
        return;
    }
    Submit(1);

    if (AInPlace)
    {
        // (the 2D thread reads this job too, for unit B; neither writes it)
        StatInPlace++;
        if (job.Line < 192)
        {
            const u32* qx[15 * 15];
            static_cast<BananaRenderer2D&>(*Rend2D_A).DrawScanlineFrom(job.Line, job.Regs[0], job.Q3D[0], JobQuarters(job, qx));
            if (job.ScreensEnabled)
                EmitA(job.DstA, job.Regs[0].DispCnt, job.BrightnessA, job.HasDisplay ? job.Display : nullptr, job.Px16);
            else
                Fill(job.DstA, 0xFF000000, job.Px16);
            Output3D = line3d;
            DoCapture(job.Line);
        }
        else
            Fill(job.DstA, job.ScreensEnabled ? 0xFFFFFFFF : 0xFF000000, job.Px16);
    }
    else if (GPU.CaptureEnable && job.Line < CaptureHeight())
    {
        // a capture of the 3D layer and/or source B: unit A stays on the 2D thread (Output2D isn't read)
        Output3D = line3d ? line3d : Rend3D->GetLine(job.Line);
        DoCapture(job.Line);
    }
}

// does this line's display capture read unit A's 2D line (Output2D[0])? With render.cap_unit_a, only a capture with
// source A (modes 0, 2, 3) of the graphics screen (DISPCAPCNT bit 24 clear) on a line it covers; source B (VRAM or the
// main memory FIFO) and the 3D layer are read on this thread without unit A's drawing
bool BananaRenderer::CaptureNeedsA(u32 line) const
{
    if (!GPU.CaptureEnable)
        return false;
    if (!BananaCapNeedA)
        return true;
    u32 cnt = GPU.CaptureCnt;
    if (((cnt >> 29) & 0x3) == 1 || (cnt & (1<<24)))
        return false;
    return line < CaptureHeight();
}

// the lines DISPCAPCNT's size covers (DoCapture's height)
u32 BananaRenderer::CaptureHeight() const
{
    u32 sz = (GPU.CaptureCnt >> 20) & 0x3;
    return sz ? 64 * sz : 128;
}

// unit A on the emulator's thread or not: switched with the 2D thread done with unit A's jobs
void BananaRenderer::SetAInPlace(bool on)
{
    if (on == AInPlace)
        return;
    auto& a = static_cast<BananaRenderer2D&>(*Rend2D_A);
    if (on)
    {
        if (Drain2D()) StatWaits++;
        a.SetCopyFn(DirectCopy, nullptr);
    }
    else
        a.SetCopyFn(CopyHook, this);  // (the 2D thread sees what was drawn here through the next job's release)
    AInPlace = on;
}

void BananaRenderer::PrepareScanlineJob(Job& job, u32 line, u32*& line3d)
{
    job.Kind = ScanBit;
    job.DstA = LineDst(GPU.ScreenSwap ? 0 : 1, line);
    job.DstB = LineDst(GPU.ScreenSwap ? 1 : 0, line);
    job.BaseA = Out[GPU.ScreenSwap ? 0 : 1];
    job.BaseB = Out[GPU.ScreenSwap ? 1 : 0];
    job.Row = line;
    job.Px16 = Out16;
    job.ScreensEnabled = GPU.ScreensEnabled;

    // the position used for drawing operations is based on VCOUNT
    line = GPU.VCount;
    job.Line = line;
    job.WaitRows = false;
    line3d = nullptr;
    if (line < 192)
    {
        // render.3d_wait2d: with the 3D frame's own rows and unit A on the 2D thread, the emulator's thread doesn't
        // wait for them (GetLine would): the 2D thread does, before it composites the line
        const bool rows = Quarter && Banana3DShare && Banana3DWait2D && QuarterRow && !AInPlace && QuarterRows &&
            QuarterRows(QuarterCtx);
        if (!rows)
            line3d = Rend3D->GetLine(line);
        for (int q = 0; q < NQJ; q++) job.Q3D[q] = job.Line3D[q * QStride];
        // (only read when BG0 is the 3D layer and enabled; render.2d_fast skips the 1 KB copy otherwise)
        if ((GPU.GPU2D_A.DispCnt & (1<<3)) && (!Banana2DFast || (GPU.GPU2D_A.LayerEnable & 1)))
        {
            if (rows)
            {
                for (int q = 0; q < NQJ; q++) job.Q3D[q] = QuarterRow(QuarterCtx, line, q * QStride);
                job.WaitRows = true;
                job.RowsGen = RowsGen(QuarterCtx);
            }
            else if (Quarter && Banana3DShare && QuarterRows && QuarterRows(QuarterCtx))
            {
                // render.3d_share: the 3D frame's own rows, not a 4 KB copy
                for (int q = 0; q < NQJ; q++) job.Q3D[q] = Quarter(QuarterCtx, line, q * QStride);
            }
            else if (Quarter)
                for (int q = 0; q < NQ; q++)
                    memcpy(job.Line3D[q], Quarter(QuarterCtx, line, q), sizeof(job.Line3D[q]));
            else
                memcpy(job.Line3D[0], line3d, sizeof(job.Line3D[0]));
        }

        static_cast<BananaRenderer2D&>(*Rend2D_A).PrepareScanline(job.Regs[0]);
        static_cast<BananaRenderer2D&>(*Rend2D_B).PrepareScanline(job.Regs[1]);

        job.BrightnessA = GPU.MasterBrightnessA;
        job.BrightnessB = GPU.MasterBrightnessB;
        const u16* display = DisplaySource(GPU, line);
        job.HasDisplay = display != nullptr;
        if (display)
            memcpy(job.Display, display, 256 * sizeof(u16));
    }
    job.LogEndScan = job.LogEnd = LogWrite;
}

// a sprite line: a job of its own, or the second half of the pending merged job (render.2d_merge)
void BananaRenderer::PrepareSpritesJob(Job& job, u32 line)
{
    job.Kind |= SpriteBit;
    job.SpriteLine = line;
    static_cast<BananaRenderer2D&>(*Rend2D_A).PrepareSprites(job.SRegs[0]);
    static_cast<BananaRenderer2D&>(*Rend2D_B).PrepareSprites(job.SRegs[1]);
    job.LogEnd = LogWrite;
}

// a merged job's scanline half handed over alone (anything but its sprite line came next)
void BananaRenderer::FlushPending()
{
    if (!Pending)
        return;
    Pending = false;
    Submit(1);
}

void BananaRenderer::DrawScanlineInPlace(u32 line)
{
    u32* dstA = LineDst(GPU.ScreenSwap ? 0 : 1, line);
    u32* dstB = LineDst(GPU.ScreenSwap ? 1 : 0, line);

    // the position used for drawing operations is based on VCOUNT
    line = GPU.VCount;
    if (line < 192)
    {
        if (Quarter)
        {
            const u32* q[15 * 15];   // (render.scale 5..15: N * N)
            for (int k = 0; k < NQ; k++) q[k] = Quarter(QuarterCtx, line, k);
            Output3D = const_cast<u32*>(q[0]);  // (display capture: quarter 0)
            static_cast<BananaRenderer2D&>(*Rend2D_A).DrawScanlineHires(line, q);
        }
        else
        {
            Output3D = Rend3D->GetLine(line);
            Rend2D_A->DrawScanline(line);
        }
        Rend2D_B->DrawScanline(line);

        if (GPU.ScreensEnabled)
        {
            EmitA(dstA, GPU.GPU2D_A.DispCnt, GPU.MasterBrightnessA, DisplaySource(GPU, line), Out16);
            EmitB(dstB, GPU.GPU2D_B.DispCnt, GPU.MasterBrightnessB, nullptr, Out16);
        }
        else
        {
            Fill(dstA, 0xFF000000, Out16);
            Fill(dstB, 0xFF000000, Out16);
        }

        if (GPU.CaptureEnable)
            DoCapture(line);
    }
    else
    {
        // scanlines outside VCOUNT 0..191 are white (black if the screens are off)
        u32 c = GPU.ScreensEnabled ? 0xFFFFFFFF : 0xFF000000;
        Fill(dstA, c, Out16);
        Fill(dstB, c, Out16);
    }
}

void BananaRenderer::DrawSprites(u32 line)
{
    if (!Thread2D)
    {
        SoftRenderer::DrawSprites(line);
        return;
    }

    if (Pending && !CaptureNeedsA(line))
    {
        // render.2d_merge: the scanline prepared just before, in the same job (its OnlyB: unit A not in place)
        Pending = false;
        Job& job = Jobs[LocalHead % NumJobs];
        PrepareSpritesJob(job, line);
        Submit(2);
        return;
    }
    FlushPending();

    SetAInPlace(CaptureNeedsA(line));

    Job& job = NewJob();
    job.Kind = 0;
    PrepareSpritesJob(job, line);
    job.OnlyB = AInPlace;
    Submit(1);

    if (AInPlace)
        static_cast<BananaRenderer2D&>(*Rend2D_A).DrawSpritesFrom(job.SpriteLine, job.SRegs[0]);
}

// on the 2D thread
void BananaRenderer::Execute(Job& job)
{
    auto& a = static_cast<BananaRenderer2D&>(*Rend2D_A);
    auto& b = static_cast<BananaRenderer2D&>(*Rend2D_B);

    bool doA = !job.OnlyB;

    if (job.Kind & ScanBit)
    {
        ApplyLog(job.LogEndScan);
        ExecuteScanline(job, a, b, doA);
    }
    if (job.Kind & SpriteBit)
    {
        ApplyLog(job.LogEnd);
        if (doA) a.DrawSpritesFrom(job.SpriteLine, job.SRegs[0]);
        b.DrawSpritesFrom(job.SpriteLine, job.SRegs[1]);
        if (Skipping)
        {
            // (render.2d_skip: what unit B's next scanline reads of the sprites: this line's OBJ line, made from these
            // registers and memory)
            SprKeyB.Line = job.SpriteLine;
            SprKeyB.Gen = GenB;
            SprKeyB.Regs = job.SRegs[1];
        }
    }
}

// render.2d_skip (the 2D thread): unit B's scanline from its line cache when everything the drawing reads is as it was
// when the cached line was drawn: the same registers (with what Prepare* found changed), the same sprite line before
// it (its registers, and memory as then), no change to the unit's memory copies since (GenB counts the copy log's
// records that changed them, byte for byte), and the same engine state (CacheEpoch: reset, savestate, new copies).
// The drawing is a function of exactly these, so the cached line is the line it would draw. Returns the line.
const u32* BananaRenderer::DrawBCached(Job& job, BananaRenderer2D& b)
{
    u32* dst = &CacheB[job.Line * 256];
    LineKey& k = KeysB[job.Line];
    LineKey cur;
    memset(&cur, 0, sizeof(cur));
    cur.Epoch = b.CacheEpoch;
    cur.Valid = 1;
    cur.GenScan = SnapKeys ? GenBNoObj : GenB;
    if (!SnapKeys) cur.Spr = SprKeyB;
    cur.Regs = job.Regs[1];
    // (OBJ mosaic rewrites the whole sprite line in place as the line is drawn: such lines are always drawn)
    if (!job.Regs[1].OBJMosaicSize[0] && memcmp(&cur, &k, sizeof(cur)) == 0 &&
        (!SnapKeys || b.SprSnapSame(SnapB[job.Line])))
    {
        b.ScanlineState(job.Regs[1]);
        StatSkipped++;
        if (Banana2DVerify && SnapKeys)
        {
            // (render.2d_verify: the line drawn anyway, against the cached one)
            alignas(16) u32 ref[256];
            b.DrawScanlineFrom(job.Line, job.Regs[1], job.Q3D[0], nullptr, ref);
            Banana2DVerifyCount(3, memcmp(ref, dst, sizeof(ref)) == 0);
        }
        return dst;
    }
    if (SnapKeys) b.SprSnapStore(SnapB[job.Line]);
    if (k.Epoch != cur.Epoch || !k.Valid) StatMiss[0]++;
    else
    {
        if (k.GenScan != cur.GenScan) StatMiss[1]++;
        if (memcmp(&k.Spr, &cur.Spr, sizeof(cur.Spr))) StatMiss[2]++;
        if (memcmp(&k.Regs, &cur.Regs, sizeof(cur.Regs))) StatMiss[3]++;
    }
    b.DrawScanlineFrom(job.Line, job.Regs[1], job.Q3D[0], nullptr, dst);
    memcpy(&k, &cur, sizeof(k));
    if (VerB) VerB[job.Line] = ++VerCtr;
    return dst;
}

// ---- render.2d_out_skip (the 2D thread, but OutputTouched) ----

void BananaRenderer::OutReset()
{
    if (!OutSlots)
        return;
    for (int i = 0; i < 8; i++)
    {
        OutSlots[i].Base = nullptr;
        OutSlots[i].Seen = OutSlots[i].Touch.load(std::memory_order_acquire);
        memset(OutSlots[i].K, 0, sizeof(OutSlots[i].K));
    }
    OutNext = 0;
}

BananaRenderer::OutSlot* BananaRenderer::FindOut(u32* base, bool make)
{
    for (int i = 0; i < 8; i++)
        if (OutSlots[i].Base == base)
            return &OutSlots[i];
    if (!make)
        return nullptr;
    OutSlot* s = &OutSlots[OutNext++ & 7];   // (more buffers than 8: the oldest forgotten, its rows drawn again)
    s->Base = base;
    s->Seen = s->Touch.load(std::memory_order_acquire);
    s->RowSeen = s->RowTouch.load(std::memory_order_acquire);
    for (auto& m : s->Rows) m.store(0, std::memory_order_relaxed);
    memset(s->K, 0, sizeof(s->K));
    return s;
}

void BananaRenderer::OutForget(u32* base, u32 row)
{
    if (!OutSkipping || Sc < 3 || !base || row >= 192)
        return;
    if (OutSlot* s = FindOut(base, false))
        s->K[row].Valid = 0;
}

// true: unit B's line is already in the buffer's row (written from the same cached line, brightness and display bit,
// with nothing else written there since): EmitB isn't needed. Else the key is recorded for the EmitB that follows
bool BananaRenderer::OutSkipB(const Job& job, const u32* srcB)
{
    if (!OutSkipping || Sc < 3 || !job.BaseB || job.Row >= 192)
        return false;
    OutSlot* s = FindOut(job.BaseB, true);
    u32 t = s->Touch.load(std::memory_order_acquire);
    if (t != s->Seen)
    {
        memset(s->K, 0, sizeof(s->K));
        s->Seen = t;
    }
    u32 rt = s->RowTouch.load(std::memory_order_acquire);
    if (rt != s->RowSeen)
    {
        s->RowSeen = rt;
        for (u32 w = 0; w < 3; w++)
            for (u64 m = s->Rows[w].exchange(0, std::memory_order_acq_rel); m; m &= m - 1)
                s->K[w * 64 + __builtin_ctzll(m)].Valid = 0;
    }
    OutKey& k = s->K[job.Row];
    if (!srcB || job.Row != job.Line)
    {
        k.Valid = 0;
        return false;
    }
    OutKey cur{ VerB[job.Line], job.BrightnessB, (u8)((job.Regs[1].DispCnt >> 16) & 1), 1 };
    if (k.Valid && k.Ver == cur.Ver && k.Bright == cur.Bright && k.On == cur.On)
    {
        StatOutSkipped++;
        return true;
    }
    k = cur;
    return false;
}

void BananaRenderer::OutputTouched(const void* base)
{
    if (!OutSlots)
        return;
    for (int i = 0; i < 8; i++)
        if ((const void*)OutSlots[i].Base == base)
            OutSlots[i].Touch.fetch_add(1, std::memory_order_acq_rel);
}

void BananaRenderer::OutputTouchedRows(const void* base, u32 row0, u32 row1)
{
    if (!OutSlots || row0 >= row1)
        return;
    if (row1 > 192)
        row1 = 192;
    for (int i = 0; i < 8; i++)
        if ((const void*)OutSlots[i].Base == base)
        {
            for (u32 r = row0; r < row1; r++)
                OutSlots[i].Rows[r >> 6].fetch_or(1ull << (r & 63), std::memory_order_relaxed);
            OutSlots[i].RowTouch.fetch_add(1, std::memory_order_acq_rel);
        }
}

void BananaRenderer::OutputTouchedAll()
{
    if (!OutSlots)
        return;
    for (int i = 0; i < 8; i++)
        OutSlots[i].Touch.fetch_add(1, std::memory_order_acq_rel);
}

void BananaRenderer::ExecuteScanline(Job& job, BananaRenderer2D& a, BananaRenderer2D& b, bool doA)
{
    if (job.Line < 192)
    {
        if (doA && job.WaitRows) WaitRows(QuarterCtx, job.Line, job.RowsGen);
        const u32* qx[15 * 15];
        if (doA) a.DrawScanlineFrom(job.Line, job.Regs[0], job.Q3D[0], JobQuarters(job, qx));
        const u32* srcB = nullptr;
        if (Skipping)
            srcB = DrawBCached(job, b);
        else
            b.DrawScanlineFrom(job.Line, job.Regs[1], job.Q3D[0]);

        OutForget(job.BaseA, job.Row);   // (unit A's row, drawn here or on the emulator's thread)
        if (job.ScreensEnabled)
        {
            if (doA)
            {
                EmitA(job.DstA, job.Regs[0].DispCnt, job.BrightnessA, job.HasDisplay ? job.Display : nullptr, job.Px16);
                if (Banana2DVerify && job.Px16)
                {
                    // (render.2d_verify with kms.rgb565: the line as the 32-bit writers make it, packed, against the
                    // RGB565 one in the buffer)
                    static thread_local std::unique_ptr<u32[]> r32;
                    static thread_local std::unique_ptr<u16[]> r16;
                    if (!r32) { r32 = std::make_unique<u32[]>(4 * 1024); r16 = std::make_unique<u16[]>(4 * 1024); }
                    EmitA32(r32.get(), job.Regs[0].DispCnt, job.BrightnessA, job.HasDisplay ? job.Display : nullptr);
                    PackRow565(r16.get(), r32.get(), 256 * NQ);
                    Banana2DVerifyCount(4, memcmp(r16.get(), job.DstA, 256 * NQ * sizeof(u16)) == 0);
                }
            }
            if (!OutSkipB(job, srcB))
            {
                EmitB(job.DstB, job.Regs[1].DispCnt, job.BrightnessB, srcB, job.Px16);
                if (Banana2DVerify && job.Px16)
                {
                    static thread_local std::unique_ptr<u32[]> r32;
                    static thread_local std::unique_ptr<u16[]> r16;
                    if (!r32) { r32 = std::make_unique<u32[]>(4 * 1024); r16 = std::make_unique<u16[]>(4 * 1024); }
                    EmitB32(r32.get(), job.Regs[1].DispCnt, job.BrightnessB, srcB);
                    PackRow565(r16.get(), r32.get(), 256 * NQ);
                    Banana2DVerifyCount(4, memcmp(r16.get(), job.DstB, 256 * NQ * sizeof(u16)) == 0);
                }
            }
            else if (Banana2DVerify)
            {
                // (render.2d_verify: the row as EmitB would write it, against what the buffer holds)
                static thread_local std::unique_ptr<u32[]> ref;
                if (!ref) ref = std::make_unique<u32[]>(256 * 16);
                EmitB(ref.get(), job.Regs[1].DispCnt, job.BrightnessB, srcB, job.Px16);
                Banana2DVerifyCount(2, memcmp(ref.get(), job.DstB, 256 * NQ * (job.Px16 ? sizeof(u16) : sizeof(u32))) == 0);
            }
        }
        else
        {
            if (doA) Fill(job.DstA, 0xFF000000, job.Px16);
            OutForget(job.BaseB, job.Row);
            Fill(job.DstB, 0xFF000000, job.Px16);
        }
    }
    else
    {
        u32 c = job.ScreensEnabled ? 0xFFFFFFFF : 0xFF000000;
        OutForget(job.BaseA, job.Row);
        OutForget(job.BaseB, job.Row);
        if (doA) Fill(job.DstA, c, job.Px16);
        Fill(job.DstB, c, job.Px16);
    }
}


// ---- the 2D thread ----
//
// Head and Tail count jobs. The emulator's thread fills Jobs[Head % NumJobs] once Head - Tail < NumJobs (the slot's
// last job is drawn: Tail's acquire), then publishes it with Head's release; the 2D thread draws jobs up to Head
// (acquire) and publishes each with Tail's release. The copy log works the same way with LogWrite and LogRead: a
// job's records are written before the job is published, and the space of applied records is reused only after
// LogRead's release. The 2D thread owns the engines' drawing state and copies; the emulator's thread touches them
// only with Tail == Head (Drain2D: Reset, savestates, switching the thread off), except unit A's while display
// capture is on (SetAInPlace waits for the 2D thread first; its jobs then leave unit A alone).
// The 2D thread sleeps on Wake when it has caught up; Kick wakes it every KickBatch jobs, at VBlank, and whenever
// the emulator's thread is about to wait for it.
// render.2d_ring=split (SetSplitRing): Head, Tail and LogRead are the ones on PLine and CLine (cache lines of their
// own), and the emulator's thread keeps the last Tail and LogRead it read (TailSeen, LogReadSeen) and reads them
// again only when the ring or the log looks full by those: they only grow, so a stale value only says "full" too
// early, and the acquire that read it still orders the slots and the log space it freed. Shared: the members
// next to Kicked and the mutex, read every time (the old code).

void BananaRenderer::SetThreaded2D(bool on)
{
    if (on == Thread2D)
        return;
    if (!on)
    {
        StopWorker();
        return;
    }
    if (!Jobs)
    {
        Jobs = std::make_unique<Job[]>(NumJobs);
        JobLine3D = std::make_unique<u32[]>(NumJobs * NQ * 256);
        JobDisplay = std::make_unique<u16[]>(NumJobs * 256);
        for (u32 i = 0; i < NumJobs; i++)
        {
            Jobs[i].Line3D = (u32 (*)[256])&JobLine3D[i * NQ * 256];
            Jobs[i].Display = &JobDisplay[i * 256];
        }
    }
    if (!Log)
        Log = std::make_unique<u8[]>(LogSize);
    RingSplit = SplitRing;
    HeadP = RingSplit ? &PLine.Head : &Head;
    TailP = RingSplit ? &CLine.Tail : &Tail;
    LogReadP = RingSplit ? &CLine.LogRead : &LogRead;
    HeadP->store(0, std::memory_order_relaxed);
    TailP->store(0, std::memory_order_relaxed);
    TailSeen = 0;
    LogWrite = 0;
    LogReadP->store(0, std::memory_order_relaxed);
    LogReadSeen = 0;
    Kicked = 0;
    LocalHead = 0;
    Units = KickedUnits = 0;
    Pending = false;
    Merging = Merge;
    Skipping = SkipLines;
    if (Skipping && !CacheB)
    {
        CacheB = std::make_unique<u32[]>(192 * 256);
        KeysB = std::make_unique<LineKey[]>(192);
    }
    if (Skipping)
        memset(KeysB.get(), 0, 192 * sizeof(LineKey));  // (Valid 0: nothing cached)
    SnapKeys = Skipping && OutSkipOn && Sc >= 3 && Banana2DFast;
    if (SnapKeys)
    {
        if (!SnapB) SnapB = std::make_unique<BananaRenderer2D::SprSnap[]>(192);
        for (int i = 0; i < 192; i++) SnapB[i].Valid = 0;
    }
    OutSkipping = Skipping && OutSkipOn;
    if (OutSkipping && !OutSlots)
    {
        OutSlots = std::make_unique<OutSlot[]>(8);
        VerB = std::make_unique<u64[]>(192);
    }
    if (OutSkipping)
    {
        OutReset();
        memset(VerB.get(), 0, 192 * sizeof(u64));
    }
    memset(&SprKeyB, 0, sizeof(SprKeyB));
    KickPending = false;
    Quit = false;
    AInPlace = false;
    static_cast<BananaRenderer2D&>(*Rend2D_A).UseCopies(CopyHook, this);
    static_cast<BananaRenderer2D&>(*Rend2D_B).UseCopies(CopyHook, this);
    Thread2D = true;
    Worker = std::thread([this] { WorkerLoop(); });
}

void BananaRenderer::StopWorker()
{
    if (!Thread2D)
        return;
    Drain2D();
    {
        std::lock_guard<std::mutex> l(M);
        Quit = true;
    }
    Wake.notify_one();
    Worker.join();
    Thread2D = false;
    static_cast<BananaRenderer2D&>(*Rend2D_A).UseCopies(nullptr, nullptr);
    static_cast<BananaRenderer2D&>(*Rend2D_B).UseCopies(nullptr, nullptr);
    AInPlace = false;
    Platform::Log(Platform::LogLevel::Info,
                  "[2d] 2D thread: %llu jobs, %llu lines with unit A drawn in place (display capture), %.1f MB through the copy "
                  "log, %llu waits for the thread (capture, full ring or log), %llu of unit B's lines from its cache (render.2d_skip)\n",
                  (unsigned long long)StatJobs, (unsigned long long)StatInPlace, StatLogBytes / 1048576.0,
                  (unsigned long long)StatWaits, (unsigned long long)StatSkipped);
    if (Skipping)
        Platform::Log(Platform::LogLevel::Info, "[2d] unit B lines drawn: new/epoch %llu, memory %llu, sprite line %llu, "
                      "registers %llu (overlap); memory changes by region: BG %llu OBJ %llu BGext %llu OBJext %llu pal %llu "
                      "OAM %llu\n", (unsigned long long)StatMiss[0], (unsigned long long)StatMiss[1],
                      (unsigned long long)StatMiss[2], (unsigned long long)StatMiss[3],
                      (unsigned long long)StatGenRegion[0], (unsigned long long)StatGenRegion[1],
                      (unsigned long long)StatGenRegion[2], (unsigned long long)StatGenRegion[3],
                      (unsigned long long)StatGenRegion[4], (unsigned long long)StatGenRegion[5]);
    if (OutSkipping)
        Platform::Log(Platform::LogLevel::Info, "[2d] %llu of unit B's lines already in the frontend's buffer, not written "
                      "again (render.2d_out_skip)\n", (unsigned long long)StatOutSkipped);
    OutSkipping = false;
}

// the emulator's thread: a copy for the line being prepared, applied by Execute before it is drawn
void BananaRenderer::LogCopy(void* dst, const void* src, u32 len)
{
    StatLogBytes += len;
    while (len)
    {
        u32 n = len < LogChunk ? len : LogChunk;
        u64 need = sizeof(LogRecord) + ((n + 15) & ~15u);
        u64 pos = LogWrite % LogSize;
        if (LogSize - pos < need)
        {
            // no room before the ring's end: skip to its start
            LogReserve(LogSize - pos);
            *(LogRecord*)&Log[pos] = { nullptr, 0 };
            LogWrite += LogSize - pos;
            pos = 0;
        }
        LogReserve(need);
        *(LogRecord*)&Log[pos] = { (u8*)dst, n };
        memcpy(&Log[pos + sizeof(LogRecord)], src, n);
        LogWrite += need;
        dst = (u8*)dst + n;
        src = (const u8*)src + n;
        len -= n;
    }
}

// room for `bytes` more: the 2D thread frees it as it draws the jobs already handed over. The records of the job
// being prepared are at most the engines' whole copies (a resync), well under LogSize, so this always ends.
void BananaRenderer::LogReserve(u64 bytes)
{
    if (RingSplit)
    {
        if (LogWrite + bytes - LogReadSeen <= LogSize)
            return;
        LogReadSeen = LogReadP->load(std::memory_order_acquire);
        if (LogWrite + bytes - LogReadSeen <= LogSize)
            return;
    }
    else if (LogWrite + bytes - LogRead.load(std::memory_order_acquire) <= LogSize)
        return;
    StatWaits++;
    Kick();
    WaitForWorker([&] { return LogWrite + bytes - LogReadP->load(std::memory_order_acquire) <= LogSize; });
}

// the 2D thread, before it draws a job
void BananaRenderer::ApplyLog(u64 end)
{
    u64 rd = LogReadP->load(std::memory_order_relaxed);
    if (rd == end)
        return;
    while (rd < end)
    {
        u64 pos = rd % LogSize;
        const LogRecord& r = *(const LogRecord*)&Log[pos];
        if (!r.Dst)
        {
            rd += LogSize - pos;
            continue;
        }
        const u8* src = &Log[pos + sizeof(LogRecord)];
        // (render.2d_skip: a record that changes unit B's copies)
        if (Skipping && static_cast<BananaRenderer2D&>(*Rend2D_B).InCopies(r.Dst) && memcmp(r.Dst, src, r.Len))
        {
            GenB++;
            int rg = static_cast<BananaRenderer2D&>(*Rend2D_B).CopyRegion(r.Dst);
            if (rg >= 0) StatGenRegion[rg]++;
            if (rg != 1 && rg != 5) GenBNoObj++;   // (OBJ VRAM and OAM: only sprite lines read them)
        }
        memcpy(r.Dst, src, r.Len);
        rd += sizeof(LogRecord) + ((r.Len + 15) & ~15ull);
    }
    LogReadP->store(rd, std::memory_order_release);
}

void BananaRenderer::WorkerLoop()
{
#ifdef __linux__
    pthread_setname_np(pthread_self(), "bananads-2d");  // for top -H and perf on the handheld
    if (Nice) setpriority(PRIO_PROCESS, 0, Nice);
#endif
    std::atomic<u32>* const headp = HeadP;
    std::atomic<u32>* const tailp = TailP;
    u32 tail = tailp->load(std::memory_order_relaxed);
    for (;;)
    {
        if (tail == headp->load(std::memory_order_acquire))
        {
            std::unique_lock<std::mutex> l(M);
            Wake.wait(l, [this] { return Quit || KickPending; });
            if (Quit)
                return;
            KickPending = false;
            continue;
        }
        Execute(Jobs[tail % NumJobs]);
        tail++;
        tailp->store(tail, std::memory_order_seq_cst);
        if (FenceWaiting.load(std::memory_order_seq_cst))
        {
            // (render.2d_fence_wait: a waiter; the flag is cleared here and set again by a waiter that still waits)
            FenceWaiting.store(false, std::memory_order_relaxed);
            { std::lock_guard<std::mutex> l(FenceM); }
            FenceCv.notify_all();
        }
        if (TestDelayUs) [[unlikely]]
            std::this_thread::sleep_for(std::chrono::microseconds(TestDelayUs));
    }
}

void BananaRenderer::Kick()
{
    if (Merging)
        HeadP->store(LocalHead, std::memory_order_release);  // (render.2d_merge: the jobs handed over here)
    Kicked = LocalHead;
    KickedUnits = Units;
    {
        std::lock_guard<std::mutex> l(M);
        KickPending = true;
    }
    Wake.notify_one();
}

BananaRenderer::Job& BananaRenderer::NewJob()
{
    u32 head = LocalHead;
    if (RingSplit)
    {
        if (head - TailSeen < NumJobs)
            return Jobs[head % NumJobs];
        TailSeen = TailP->load(std::memory_order_acquire);
        if (head - TailSeen < NumJobs)
            return Jobs[head % NumJobs];
    }
    else if (head - Tail.load(std::memory_order_acquire) < NumJobs)
        return Jobs[head % NumJobs];
    StatWaits++;
    Kick();
    WaitForWorker([&] { return head - TailP->load(std::memory_order_acquire) < NumJobs; });
    return Jobs[head % NumJobs];
}

// units: the lines in the job (a merged job is two), counted for render.2d_kick as the jobs before merging were
void BananaRenderer::Submit(u32 units)
{
    u32 head = ++LocalHead;
    // (render.2d_merge: every 8th job too, without a wake-up, so a 2D thread still awake goes on with them as it did
    // with a store per job: the frame's last lines aren't all left for the wake-up at VBlank)
    if (!Merging || !(head & 7))
        HeadP->store(head, std::memory_order_release);
    StatJobs += units;
    Units += units;
    if (Units - KickedUnits >= KickBatch)
        Kick();
}

// a wait for the 2D thread (render.2d_fence_wait). Blocking: the flag is set with sequential consistency before the
// condition is tested again, and the 2D thread publishes Tail the same way before it reads the flag, so either the
// re-test sees the new Tail or the 2D thread sees the flag and notifies under the mutex; the timed wait is a safety
// net only. Spinning (the default): as before
template<class Pred> void BananaRenderer::WaitForWorker(Pred pred) const
{
    if (!FenceBlock)
    {
        while (!pred())
            std::this_thread::yield();
        return;
    }
    while (!pred())
    {
        FenceWaiting.store(true, std::memory_order_seq_cst);
        std::unique_lock<std::mutex> l(FenceM);
        if (pred())
            break;
        FenceCv.wait_for(l, std::chrono::milliseconds(1));
    }
}

bool BananaRenderer::Drain2D()
{
    if (!Thread2D)
        return false;
    FlushPending();
    u32 head = LocalHead;
    if (TailP->load(std::memory_order_acquire) == head)
        return false;
    Kick();
    WaitForWorker([&] { return TailP->load(std::memory_order_acquire) == head; });
    return true;
}

void BananaRenderer::WaitFence(u32 fence) const
{
    WaitForWorker([&] { return (s32)(TailP->load(std::memory_order_acquire) - fence) >= 0; });
}

// the next frame's 3D: Gengis draws it into the rows the frame before last showed (render.3d_share), which that
// frame's jobs may still read with render.2d_lazy
void BananaRenderer::Start3DRendering()
{
    FlushPending();
    if (LazyFrames)
        WaitFence(FenceCur);
    SoftRenderer::Start3DRendering();
}

void BananaRenderer::VBlank()
{
    // the frame's last lines: drawn while the emulator runs VBlank
    FlushPending();
    if (Thread2D && LocalHead != Kicked)
        Kick();
}

void BananaRenderer::SwapBuffers()
{
    if (LazyFrames && Thread2D && !AInPlace)
    {
        // render.2d_lazy: this frame's last jobs handed over, and only the frame before waited for (the buffers the
        // next frame's lines go into: the other back buffer, or a scanout slot the frontend frees after its fence)
        FlushPending();
        if (LocalHead != Kicked)
            Kick();
        FencePrev = FenceCur;
        FenceCur = LocalHead;
        WaitFence(FencePrev);
    }
    else
    {
        Drain2D();  // the frame's lines are all in the back buffer (or SetOutput's)
        FencePrev = FenceCur = LocalHead;
    }
    Front[0] = Out[0];
    Front[1] = Out[1];
    Front16 = Out16;
    SoftRenderer::SwapBuffers();
}

void BananaRenderer::Reset()
{
    Drain2D();
    SoftRenderer::Reset();
    for (auto& b : HiFB)
        for (auto& f : b)
            if (f) memset(f.get(), 0, 256 * 192 * NQ * sizeof(u32));
    // GPU::Reset clears the VRAM flats next, without dirty bits
    static_cast<BananaRenderer2D&>(*Rend2D_A).Resync();
    static_cast<BananaRenderer2D&>(*Rend2D_B).Resync();
}

void BananaRenderer::Resync2D()
{
    Drain2D();
    static_cast<BananaRenderer2D&>(*Rend2D_A).Resync();
    static_cast<BananaRenderer2D&>(*Rend2D_B).Resync();
}

void BananaRenderer::PostSavestate()
{
    Resync2D();
    SoftRenderer::PostSavestate();
}

void BananaRenderer::Stop()
{
    Drain2D();
    SoftRenderer::Stop();
    for (auto& b : HiFB)
        for (auto& f : b)
            if (f) memset(f.get(), 0, 256 * 192 * NQ * sizeof(u32));
}

void BananaRenderer::PreSavestate()
{
    Drain2D();
    SoftRenderer::PreSavestate();
}

}
