// Gengis Engine as melonDS's 3D renderer (render.renderer=gengis): SuperDrastic's rasterizer at 1x or 2x (gengis/gx.c,
// render.scale),
// fed from melonDS's GPU3D state, on a pool of render threads. melonDS's 2D renderer composites its lines as it does
// the software 3D renderer's. docs/GENGIS.md says what it does differently from melonDS's renderer.
#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>

#include "GPU3D.h"
#include "GPU_Soft.h"
#ifdef BANANADS_2D
#include "GPU_Banana.h"
#endif

extern "C" {
#include "gx.h"
}

namespace bananads {

class GengisRenderer3D : public melonDS::Renderer3D {
public:
    GengisRenderer3D(melonDS::GPU3D& gpu3D, int threads, bool defer, int scale = 1);
    ~GengisRenderer3D() override;
    void Reset() override;
    void RenderFrame() override;
    void FinishRendering() override;
    void FinishAll() { WaitAll(); }  // (every bin of the frame, whatever render.gengis_vbwait: before a savestate)
    void RestartFrame() override {}
    melonDS::u32* GetLine(int line) override;  // at 2x (3x): quarter 0 of the line
    int Scale() const { return Scale_; }
    // render.widescreen (set before construction): 1 renders the wide 3D layer (gxw*.c: lines of GX_WIDE_PX pixels at
    // 1x, the DS's 256 in their middle; GPU3D::SetWide gives it the wider view). Only at 1x and 2x (Wide() says
    // whether it took). The 2D side reads the middle (QuarterRow), as without
    static int WideReq;
    bool Wide() const { return Lw_ != GX_W; }
    // DS line `line` of the 3D frame the DS frame that just ended showed (RenderFrame at its line 215 made it
    // Shown, its bins all drawn), in the wide layer: Scale_ rows of Scale_ * GX_WIDE_PX pixels, every row as its
    // pixels s k + p for p = 0..Scale_-1 in turn (GX_WIDE_PX each), r6 | g6 << 8 | b6 << 16 | a5 << 24. Valid after
    // run_frame until the next frame's line 215 (which renders into the other buffer only once more); null before
    // any frame
    const melonDS::u32* WideLine(int line) const;
    // the game's DISP3DCNT bits the picture may use (render.edge_marking, render.fog): the others are cleared
    // before the rasterizer sees them
    static void SetEffects(bool edge_marking, bool fog) {
        DispMask = ~0u & ~(edge_marking ? 0u : 1u << 5) & ~(fog ? 0u : 1u << 7);
    }
    static melonDS::u32 DispMask;
    // render.gengis_help: when the emulator's thread needs a bin that isn't drawn yet, it draws one itself: 2 always,
    // 1 (the default) only once a render thread has converted the frame (its polygons and textures, the long part,
    // kept off the emulator's thread), 0 never (it waits); with no render threads it always does
    static int Help;
    static int Reuse;  // render.gengis_reuse: a bin with the last rendered frame's inputs is copied (BinKeys); 2: rendered
                       // and compared with the copy (a check: [gengis] lines and the stats' "checked bad")
    static int Trim;  // render.gengis_trim: opaque polygons skip the bins' context lines when edge marking is off
    static int Zva;  // render.gengis_zva: dc zva before the clear's and the 2x output's stores (same bytes)
    static int TexInval;  // render.gengis_texinval: 1 (blocks) drops only the textures whose VRAM changed, 0 all
    static int HrNeon;  // render.gengis_hrneon: decal/toon/highlight polygons on NEON batches (hrneon.c); -1: at 3x and 4x
    static int Crc;  // render.gengis_crc: a CRC of every finished 3D frame, logged per 60 (a check)
    uint32_t CrcFold = 0; unsigned CrcN = 0;
    static int VbWait;  // render.gengis_vbwait: 1 VBlank waits for all bins, 0 for the conversion only; -1: 0 at 3x and 4x
    bool VbConvOnly = false;
    static int KeySkip;  // render.gengis_keyskip (3x, 4x): render.gengis_reuse's keys only now and then while nothing is reusable
    unsigned ReuseMiss = 0, KeyFrames = 0;
    static int Units;  // render.gengis_units: 4x sub-bins as work units (default 2: 16-line bins)
    static int UnitsLow;  // render.gengis_units_low: the same at 3x and 2x (0: whole bins)
    static int Lazy;  // render.gengis_lazy (gx.c); -1: at 3x and 4x
    static int Verify;  // render.gengis_verify: every rendered bin rendered again on the reference paths (gx_ref) and compared
    std::atomic<uint64_t> VerBins{0}, VerBad{0}, VerNewNs{0}, VerRefNs{0};
    void RenderBin(unsigned b, uint32_t* dst);
    static int Stats;  // render.gengis_stats: a [gengis-stats] line every N rendered frames (0: off)
    static int Nice;  // sched.gengis_nice: the workers' nice value (0: the default)
    // render.gengis_ab (a device measurement aid, default off): a list of modes the renderer cycles through every
    // render.gengis_ab_secs seconds, logged as "[gengis] ab mode N" (the kms.stats windows between two such lines ran
    // in that mode): N >= 1 render threads take part, 0 = no rasterization (the 3D layer keeps its last frame: wrong
    // pictures, for an upper bound of what the 3D costs the other threads)
    static std::vector<int> OptAb;  // render.gengis_optab: M2's in-run A/B, a list of option masks (1 hrneon, 2 defer, 4 lazy) cycled every render.gengis_ab_secs
    size_t OptIdx = 0;
    std::chrono::steady_clock::time_point OptNext{};
    static std::vector<int> AbModes;  // (modes 11..19: render.gengis_wake=1..9 with the late wake)
    // render.gengis_wake: the render threads woken at a frame's start; the others join the frame only when a bin is
    // late (the 2D thread or the emulator's thread waits for a bin not drawn yet). 3 bursting workers beside the
    // emulator's, the 2D and the presenter threads took cores and shared cache from the emulator's thread
    static int WakeN;
    std::atomic<unsigned long> LateFrames{0};
    static double AbSecs;
    unsigned long EmuBins = 0, EmuConverts = 0;  // drawn and converted on the emulator's thread (logged at the end)
    std::atomic<unsigned long> AllBins{0};
    // at 2x, DS line `line`'s four 256-pixel lines: quarter q is 2x row 2 * line + (q >> 1), its even pixels (q & 1
    // clear) or odd ones, with the X scroll applied
    const melonDS::u32* GetQuarter(int line, int q);
    static const melonDS::u32* QuarterFn(void* self, melonDS::u32 line, int q) {
        return static_cast<GengisRenderer3D*>(self)->GetQuarter((int)line, q);
    }
    // GetQuarter's lines are the frame's own rows (no X scroll, no aborted frame: else a scratch line, rewritten by
    // the next call): final once it has waited for their bin, and unchanged through the next frame's rendering (two
    // buffers), i.e. until the frame after next starts at line 215, long after this frame's end
    bool QuarterRows() const { return !GPU3D.AbortFrame && !GPU3D.RenderXPos; }
    static bool QuarterRowsFn(void* self) { return static_cast<GengisRenderer3D*>(self)->QuarterRows(); }
    // render.3d_wait2d: GetQuarter's row without waiting for its bin (when QuarterRows holds), the render that will
    // draw it, and a wait for that render's bin of a line, for the 2D thread (the bin drawn by then, or a later
    // render's: those go into the other buffer). The emulator's thread then waits for the frame only at VBlank.
    const melonDS::u32* QuarterRow(int line, int q) const {
        if (line >= GX_H) line = GX_H - 1;
        if (Lw_ != GX_W)   // (render.widescreen: the DS screen's 256 pixels in the middle of each wide line)
            return Out + (Scale_ * line + q / Scale_) * Scale_ * Lw_ + (q % Scale_) * Lw_ + GX_WIDE_PAD;
        if (Scale_ >= 3) return Out + (Scale_ * line + q / Scale_) * Scale_ * GX_W + (q % Scale_) * GX_W;  // (3x, 4x: 9, 16)
        return Scale_ == 2 ? Out + (2 * line + (q >> 1)) * 2 * GX_W + (q & 1) * GX_W : Out + line * GX_W;
    }
    void WaitRows(int line, unsigned gen);
    static const melonDS::u32* QuarterRowFn(void* self, melonDS::u32 line, int q) {
        return static_cast<GengisRenderer3D*>(self)->QuarterRow((int)line, q);
    }
    static unsigned RowsGenFn(void* self) { return static_cast<GengisRenderer3D*>(self)->Frame.gen; }
    static void WaitRowsFn(void* self, melonDS::u32 line, unsigned gen) { static_cast<GengisRenderer3D*>(self)->WaitRows((int)line, gen); }

private:
    struct Texture {
        gx_texture t{};
        // the 512-byte blocks of texture VRAM (1024) and texture palette VRAM (256) the decode read: the entry stays
        // valid while none of them is dirty (render.gengis_texinval=blocks)
        uint64_t texblk[1024 / 64] = {}, palblk[256 / 64] = {};
        std::vector<uint32_t> texels;
        std::vector<uint8_t> idx;
        std::vector<uint32_t> pal;
    };
    const gx_texture* GetTexture(uint32_t texparam, uint32_t texpal);
    void Decode(Texture& tx, uint32_t texparam, uint32_t texpal);
    void Convert();
    bool RenderOne(bool emu = false);  // claim and render a bin of the frame; false when none is left
    void WaitBin(unsigned bin);
    void WaitAll();
    void Worker(int idx);
    void StatsLine();
    void BinKeys();
    std::vector<uint8_t> BinKey[GX_NBINS], NewKey[GX_NBINS];
    bool BinReuse[GX_NBINS] = {};
    uint32_t* LastOut = nullptr;  // the last rendered frame's rows (the other buffer)
    uint64_t TexSerial = 0;
    std::atomic<uint64_t> StReused{0}, StReuseBad{0};
    unsigned long StWhy[11] = {}, StSameTex = 0;
    size_t StaleBytes = 0;
    std::unordered_map<uint64_t, std::unique_ptr<Texture>> Stale;  // dropped decodes (GetTexture's same-content test)
    void InvalidateTextures(const uint64_t* texdirty, const uint64_t* paldirty, bool tex, bool pal);
    std::atomic<uint64_t> StBinNs{0}, StBinMax{0}, StLastNs{0}, StPxOpa{0}, StPxTrl{0}, StPolyLines{0};
    uint64_t StConvNs = 0, StDecNs = 0, StDecoded = 0, StDecTexels = 0, StOpa = 0, StTrl = 0, StWaitNs = 0, StStartNs = 0;
    unsigned long StClears = 0, StFrames = 0, StRendered = 0;

    std::unordered_map<uint64_t, std::unique_ptr<Texture>> Textures;
    std::vector<gx_poly> Polys, Trl;  // (Trl: Convert's translucent ones, kept to keep its capacity)
    std::vector<uint32_t> YRange;  // Frame.yr
    gx_frame Frame{};
    int Scale_;
    unsigned Lw_ = GX_W;   // a 1x line's pixels in Out (GX_W; GX_WIDE_PX with render.widescreen)
    // two frames' rows, alternated by each frame rendered: a frame's stay as they are through the next frame's
    // rendering, so the 2D thread can read them (QuarterRows) until the frame's end without a wait at the next start
    // (64-byte aligned, Scale_^2 * GX_H * GX_W each: 1x GX_H lines of GX_W; 2x gx2_render_bin's rows; 3x gx3's)
    uint32_t* OutBuf[2] = {};
    uint32_t* Out = nullptr;                           // the frame being rendered or shown
    const uint32_t* Shown = nullptr;                   // (render.widescreen) Out as the last RenderFrame found it
    size_t OutWords() const { return (size_t)GX_H * Lw_ * Scale_ * Scale_; }
    alignas(16) uint32_t Scrolled[16][GX_W];

    // the frame's bins: claimed by the workers (and by the emulator's thread while it waits for one)
    // (render.gengis_units: at 4x each frame bin's two 32-line halves (gx4.c's sub-bins) are claimed, drawn and
    // waited for as units of their own: NU = GX_NBINS * Sub)
    unsigned Sub = 1, NU = GX_NBINS;
    std::atomic<unsigned> Next{4 * GX_NBINS};
    std::atomic<unsigned> Done[8 * GX_NBINS];   // (up to 8 units a frame bin: render.gengis_units=3)
    std::atomic<int> Converted{2};  // the frame's conversion: 0 to do, 1 being done, 2 done
    unsigned Gen = 0;
    std::mutex M;
    std::condition_variable Wake, WakeLate, BinDone, ConvDone;  // WakeLate: the render threads past Active (render.gengis_wake)
     // ConvDone: the frame's conversion finished (a waiter blocks, no spin)
    bool Quit = false;
    int Active = 1 << 30;     // render threads woken at a frame's start (render.gengis_wake, render.gengis_ab)
    bool LateWake = true;     // the others join when a bin is late
    std::atomic<bool> Late{false};  // this frame: a waiter found a bin not drawn (set under M)
    void MarkLate();
    std::atomic<int> LateHold{0};   // frames left that wake every render thread at the start (after a late one)
    bool NoRaster = false;
    size_t AbIdx = 0;
    std::chrono::steady_clock::time_point AbNext{};
    std::vector<std::thread> Threads;
};

// before a savestate: BananaRenderer's 2D thread (render.2d_thread) idle
// and after one: its copies of VRAM made again (GPU::DoSavestate clears the VRAM flats without dirty bits)
inline void Drain2D(melonDS::SoftRenderer*) {}
inline void Resync2D(melonDS::SoftRenderer*) {}
// render.scale=2 (3): the 2D side composites the four (nine) quarters (only the Banana 2D engine; the caller makes sure)
inline void SetHires(melonDS::SoftRenderer*, GengisRenderer3D*, int) {}
#ifdef BANANADS_2D
inline void Drain2D(melonDS::BananaRenderer* r) { r->Drain2D(); }
inline void Resync2D(melonDS::BananaRenderer* r) { r->Resync2D(); }
inline void SetHires(melonDS::BananaRenderer* r, GengisRenderer3D* g, int scale) {
    if (scale >= 2) {
        r->SetHires(&GengisRenderer3D::QuarterFn, g, &GengisRenderer3D::QuarterRowsFn, scale);
        r->SetHiresRows(&GengisRenderer3D::QuarterRowFn, &GengisRenderer3D::RowsGenFn, &GengisRenderer3D::WaitRowsFn);
    }
}
#endif

// a software renderer (melonDS's, or BananaRenderer with the Banana 2D engine) with Gengis as the 3D renderer
template <class Base>
class GengisRendererOn : public Base {
public:
    GengisRendererOn(melonDS::NDS& nds, int threads, bool defer, int scale = 1) : Base(nds) {
        auto r = std::make_unique<GengisRenderer3D>(this->GPU.GPU3D, threads, defer, scale);
        SetHires(this, r.get(), scale);
        this->Rend3D = std::move(r);
    }
    void PreSavestate() override {
        Drain2D(this);
        static_cast<GengisRenderer3D*>(this->Rend3D.get())->FinishAll();   // (all bins, whatever render.gengis_vbwait)
    }
    void PostSavestate() override { Resync2D(this); }
    void SetRenderSettings(melonDS::RendererSettings&) override {}
    GengisRenderer3D* Gengis() { return static_cast<GengisRenderer3D*>(this->Rend3D.get()); }
};
using GengisSoftRenderer = GengisRendererOn<melonDS::SoftRenderer>;
#ifdef BANANADS_2D
using GengisBananaRenderer = GengisRendererOn<melonDS::BananaRenderer>;
#endif

}  // namespace bananads
