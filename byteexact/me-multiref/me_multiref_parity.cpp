// me_multiref_parity.cpp -- byte-exact parity driver for me_multiref.comp
// (U10, multi-reference ME selection, encoder/me.c + encoder/analyse.c).
//
// C reference: the multi-ref selection portions copied verbatim (with
// minimal stubs) from x264-vulkan:
//   * refine_subpel SATD-recompute gate + halfpel-threshold early
//     termination (me.c:925-944), COST_MV_SATD chroma gating (me.c:826-863,
//     b_chroma_me at me.c:872), x264_me_refine_qpel ref-cost subtraction
//     (me.c:801-810), mc_weight opscale (common/mc.c:117-136), and the
//     analyse.c winner loops (m.cost += i_ref_cost; if (m.cost < best)
//     copy; i_halfpel_thresh -= / += i_ref_cost around the search).
// Per-reference search/MC interpolation are stubbed by fixture-supplied
// motion-compensated samples (the `src` COST_MV_SATD diffs against),
// exactly the boundary motion_search.comp already draws.

#include "../harness/parity_harness.hpp"

#include <climits>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <random>
#include <vector>

namespace {

// ---------------- layout (must match me_multiref.comp) ----------------
constexpr int CASE_STRIDE = 8640;
constexpr int REF_BASE = 800;
constexpr int REF_STRIDE = 1568;
constexpr int OUT_STRIDE = 64;
constexpr int COST_MAX = (1 << 28);
constexpr int PLANE = 256;
constexpr int kPixW[7] = {16, 16, 8, 8, 8, 4, 4};
constexpr int kPixH[7] = {16, 8, 16, 8, 4, 8, 4};

// ---------------- verbatim C reference pieces ----------------
// common/mc.c:117-118,125-136 mc_weight (8-bit: i_offset*(1<<(8-8)) == i_offset)
inline int clip_pixel(int v) { return v < 0 ? 0 : v > 255 ? 255 : v; }
int mc_weight_pixel(int px, bool enabled, int scale, int denom, int offset) {
    if (!enabled) return px; // weight->weightfn == NULL: get_ref returns src
    if (denom >= 1)
        return clip_pixel(((px * scale + (1 << (denom - 1))) >> denom) + offset); // opscale
    return clip_pixel(px * scale + offset);                                        // opscale_noden
}

struct Weight { bool enabled = false; int scale = 64, denom = 0, offset = 0; };
struct RefIn {
    int startCost = 0, costMvStart = 0, costMvCand = 0, iRefCost = 0;
    int mvSX = 0, mvSY = 0, mvCX = 0, mvCY = 0;
    Weight w[3]; // luma, U, V
    uint8_t lumaStart[PLANE]{}, lumaCand[PLANE]{};
    uint8_t uStart[PLANE]{}, uCand[PLANE]{}, vStart[PLANE]{}, vCand[PLANE]{};
};
struct CaseIn {
    int nRef = 1, iPixel = 0, mode = 0; // 0 = me_search_ref, 1 = me_refine_qpel
    bool bChromaFlag = false, chroma444 = false, threshOn = false, useSatdDiff = false;
    int dirCand = 0, odir = -1, threshInit = INT_MAX;
    uint8_t fencY[PLANE]{}, fencU[PLANE]{}, fencV[PLANE]{};
    RefIn ref[5];
};
struct RefOut {
    int costExcl = 0, costIncl = 0, mvX = 0, mvY = 0, costMv = 0, chromaMask = 0;
    bool early = false;
};
struct CaseOut {
    int bestRef = -1, bestMvX = 0, bestMvY = 0, bestCost = INT_MAX;
    int bestCostMv = 0, bestRefCost = 0, threshFinal = INT_MAX;
    RefOut r[5];
};

int sadPlane(const uint8_t* fenc, const uint8_t* src, int w, int h, const Weight& wt) {
    int sum = 0;
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            int f = fenc[y * 16 + x];
            int s = mc_weight_pixel(src[y * 16 + x], wt.enabled, wt.scale, wt.denom, wt.offset);
            sum += abs(f - s);
        }
    return sum;
}

// Branch-coverage counters (driver-only; not part of the reference logic).
struct Stats {
    long cases = 0, chromaU = 0, chromaBoth = 0, chromaSkipLuma = 0,
         chromaSkipV = 0, earlyExit = 0, dirGateSkip = 0, tieEvents = 0,
         winnerByRef[5] = {0, 0, 0, 0, 0}, weightedEvals = 0;
};

// COST_MV_SATD cost assembly with chroma gating (me.c:831-862), returning
// the gated cost; *mask gets bit0/bit1 for U/V actually added.
inline int gatedCost(int bcost, int lumaSad, int mvCost, int uSad, int vSad,
                     bool bChromaMe, int* mask, Stats* st) {
    int cost = lumaSad + mvCost;
    *mask = 0;
    if (bChromaMe && cost < bcost) {
        cost += uSad; *mask |= 1;
        if (cost < bcost) { cost += vSad; *mask |= 2; }
        else if (st) st->chromaSkipV++;
    } else if (bChromaMe && st) st->chromaSkipLuma++;
    return cost;
}

// refine_subpel (me.c:865-992) restricted to the modelled sequence:
// SATD recompute gate (925-929), halfpel-threshold gate (932-944), then the
// single given qpel candidate through COST_MV_SATD's outer dir gate and
// chroma gate (827, 956-959). mode==1 models x264_me_refine_qpel
// (b_refine_qpel=1, me.c:801-810) where the recompute/threshold are absent.
RefOut refineOne(const CaseIn& c, const RefIn& m, bool bChromaMe, int thresh,
                 int* threshAdjOut, Stats* st) {
    const int bw = kPixW[c.iPixel], bh = kPixH[c.iPixel];
    const int cw = c.chroma444 ? bw : bw >> 1;
    const int ch = c.chroma444 ? bh : bh >> 1;
    RefOut o;
    int bmx = m.mvSX, bmy = m.mvSY;
    int bcost = m.startCost;
    int bcostMv = m.costMvStart;
    int bmask = 0;
    bool early = false;
    int threshAdj = thresh;

    if (c.mode == 1) {
        /* x264_me_refine_qpel (me.c:806-807) */
        if (c.iPixel <= 3 /* PIXEL_8x8 */) bcost -= m.iRefCost;
    } else {
        /* me.c:925-929 */
        if (c.useSatdDiff || bChromaMe) {
            bcost = COST_MAX;
            int luma = sadPlane(c.fencY, m.lumaStart, bw, bh, m.w[0]);
            int u = sadPlane(c.fencU, m.uStart, cw, ch, m.w[1]);
            int v = sadPlane(c.fencV, m.vStart, cw, ch, m.w[2]);
            if (m.w[0].enabled || m.w[1].enabled || m.w[2].enabled) st->weightedEvals++;
            int mask = 0;
            int cost = gatedCost(bcost, luma, m.costMvStart, u, v, bChromaMe, &mask, st);
            /* COPY4_IF_LT */
            if (cost < bcost) { bcost = cost; bcostMv = m.costMvStart; bmask = mask; }
        }
        /* me.c:932-944 */
        if (c.threshOn) {
            if (((bcost * 7) >> 3) > threshAdj) {
                early = true;
                st->earlyExit++;
            } else if (bcost < threshAdj) {
                threshAdj = bcost;
            }
        }
    }

    if (!early) {
        /* COST_MV_SATD outer gate (me.c:827) */
        const bool bRefineQpel = c.mode == 1;
        if (bRefineQpel || ((c.dirCand ^ 1) != c.odir)) {
            int luma = sadPlane(c.fencY, m.lumaCand, bw, bh, m.w[0]);
            int u = sadPlane(c.fencU, m.uCand, cw, ch, m.w[1]);
            int v = sadPlane(c.fencV, m.vCand, cw, ch, m.w[2]);
            if (m.w[0].enabled || m.w[1].enabled || m.w[2].enabled) st->weightedEvals++;
            int mask = 0;
            int cost = gatedCost(bcost, luma, m.costMvCand, u, v, bChromaMe, &mask, st);
            /* COPY4_IF_LT (me.c:862) */
            if (cost < bcost) {
                bcost = cost; bmx = m.mvCX; bmy = m.mvCY;
                bcostMv = m.costMvCand; bmask = mask;
            }
        } else {
            st->dirGateSkip++;
        }
    }

    o.costExcl = bcost; o.mvX = bmx; o.mvY = bmy; o.costMv = bcostMv;
    o.chromaMask = bmask; o.early = early;
    *threshAdjOut = threshAdj;
    return o;
}

// The analyse.c multi-reference winner loop (p16x16 form, me.c callers in
// analyse.c:1268-1314; the other partitions differ only in that the
// threshold adjustment is applied in the p16x16 loop -- modelled by
// threshOn).
CaseOut runRef(const CaseIn& c, Stats* st) {
    CaseOut o;
    const bool bChromaMe = c.bChromaFlag && (c.iPixel <= 3 /*PIXEL_8x8*/ || c.chroma444);
    int thresh = c.threshInit;
    o.bestCost = INT_MAX;
    for (int iRef = 0; iRef < c.nRef; ++iRef) {
        const RefIn& m = c.ref[iRef];
        int threshAdj = thresh;
        if (c.threshOn) threshAdj -= m.iRefCost; // analyse.c:1271
        int adjOut = threshAdj;
        o.r[iRef] = refineOne(c, m, bChromaMe, threshAdj, &adjOut, st);
        if (c.threshOn) { thresh = adjOut + m.iRefCost; } // analyse.c:1310
        o.r[iRef].costIncl = o.r[iRef].costExcl + m.iRefCost; // analyse.c:1309
        if (o.r[iRef].costIncl < o.bestCost) { // analyse.c:1312, strict <
            o.bestCost = o.r[iRef].costIncl;
            o.bestRef = iRef;
            o.bestMvX = o.r[iRef].mvX; o.bestMvY = o.r[iRef].mvY;
            o.bestCostMv = o.r[iRef].costMv; o.bestRefCost = m.iRefCost;
        } else if (o.r[iRef].costIncl == o.bestCost) {
            st->tieEvents++;
        }
        if (o.r[iRef].chromaMask & 1) st->chromaU++;
        if (o.r[iRef].chromaMask == 3) st->chromaBoth++;
    }
    o.threshFinal = thresh;
    if (o.bestRef >= 0) st->winnerByRef[o.bestRef]++;
    return o;
}

// ---------------- fixture generation ----------------
int mvCostOf(int mx, int my) { return 13 + 7 * abs(mx) + 11 * abs(my); }

void fillPlane(std::mt19937& rng, uint8_t* p, int lo, int hi) {
    std::uniform_int_distribution<int> d(lo, hi);
    for (int i = 0; i < PLANE; ++i) p[i] = uint8_t(d(rng));
}
void copyPlane(const uint8_t* s, uint8_t* d) { memcpy(d, s, PLANE); }
void shiftPlane(std::mt19937& rng, const uint8_t* s, uint8_t* d, int delta) {
    std::uniform_int_distribution<int> n(-3, 3);
    for (int i = 0; i < PLANE; ++i) {
        int v = int(s[i]) + delta + n(rng);
        d[i] = uint8_t(v < 0 ? 0 : v > 255 ? 255 : v);
    }
}

Weight makeWeight(int profile, std::mt19937& rng) {
    Weight w;
    switch (profile) {
        case 0: return w; // disabled
        case 1: w.enabled = true; w.scale = 64; w.denom = 0; w.offset = 0; return w;
        case 2: w.enabled = true; w.scale = 96; w.denom = 3; w.offset = -7; return w;
        default: w.enabled = true; w.scale = 40; w.denom = 5; w.offset = 23; return w;
    }
}

CaseIn makeRandomCase(std::mt19937& rng, int iPixel, int nRef, int variant) {
    CaseIn c;
    c.iPixel = iPixel; c.nRef = nRef;
    c.mode = variant & 1;
    int wprof = (variant >> 1) & 3;
    c.bChromaFlag = (variant >> 3) & 1;
    c.chroma444 = (variant >> 4) & 1;
    c.threshOn = (variant >> 5) & 1;
    c.useSatdDiff = (variant >> 6) & 1;
    // dir gate combos: (0,-1) pass, (-2,-1) skip in mode0, (1,0) skip, (3,2) pass
    static const int dirs[4][2] = {{0, -1}, {-2, -1}, {1, 0}, {3, 2}};
    c.dirCand = dirs[variant & 3][0]; c.odir = dirs[variant & 3][1];
    if (c.threshOn) {
        static const int th[5] = {INT_MAX, 0, 300, 2000, 20000};
        c.threshInit = th[variant % 5];
    }
    fillPlane(rng, c.fencY, 20, 235);
    fillPlane(rng, c.fencU, 20, 235);
    fillPlane(rng, c.fencV, 20, 235);
    static const int starts[5] = {0, 800, 5000, 40000, COST_MAX};
    for (int r = 0; r < nRef; ++r) {
        RefIn& m = c.ref[r];
        for (int pl = 0; pl < 3; ++pl) m.w[pl] = makeWeight(wprof, rng);
        m.iRefCost = 7 * r + 3;
        m.mvSX = int(rng() % 65) - 32; m.mvSY = int(rng() % 65) - 32;
        m.mvCX = m.mvSX + int(rng() % 5) - 2; m.mvCY = m.mvSY + int(rng() % 5) - 2;
        m.costMvStart = mvCostOf(m.mvSX, m.mvSY);
        m.costMvCand = mvCostOf(m.mvCX, m.mvCY);
        m.startCost = starts[(variant + r) % 5];
        if (c.mode == 1 && m.startCost < m.iRefCost) m.startCost = m.iRefCost + 100;
        int pat = (variant + r) % 4;
        if (pat == 0) { // candidate == fenc (zero SAD when unweighted)
            copyPlane(c.fencY, m.lumaCand); copyPlane(c.fencU, m.uCand); copyPlane(c.fencV, m.vCand);
            shiftPlane(rng, c.fencY, m.lumaStart, 40);
            shiftPlane(rng, c.fencU, m.uStart, 40);
            shiftPlane(rng, c.fencV, m.vStart, 40);
        } else if (pat == 1) { // start == fenc, candidate noisy
            copyPlane(c.fencY, m.lumaStart); copyPlane(c.fencU, m.uStart); copyPlane(c.fencV, m.vStart);
            shiftPlane(rng, c.fencY, m.lumaCand, 8);
            shiftPlane(rng, c.fencU, m.uCand, 30);
            shiftPlane(rng, c.fencV, m.vCand, 30);
        } else if (pat == 2) { // all random planes
            fillPlane(rng, m.lumaStart, 0, 255); fillPlane(rng, m.lumaCand, 0, 255);
            fillPlane(rng, m.uStart, 0, 255); fillPlane(rng, m.uCand, 0, 255);
            fillPlane(rng, m.vStart, 0, 255); fillPlane(rng, m.vCand, 0, 255);
        } else { // near copies
            shiftPlane(rng, c.fencY, m.lumaStart, 3);
            shiftPlane(rng, c.fencU, m.uStart, 3);
            shiftPlane(rng, c.fencV, m.vStart, 3);
            shiftPlane(rng, c.fencY, m.lumaCand, 1);
            shiftPlane(rng, c.fencU, m.uCand, 1);
            shiftPlane(rng, c.fencV, m.vCand, 1);
        }
    }
    return c;
}

// Targeted chroma-gate cases (weighted off, mode=1 so bcost is known):
// bcostPre is set relative to the candidate's gated components.
CaseIn makeGateCase(std::mt19937& rng, int iPixel, int level, bool chroma444) {
    CaseIn c;
    c.iPixel = iPixel; c.nRef = 1; c.mode = 1;
    c.bChromaFlag = true; c.chroma444 = chroma444;
    c.dirCand = 0; c.odir = -1;
    fillPlane(rng, c.fencY, 80, 160);
    fillPlane(rng, c.fencU, 80, 160);
    fillPlane(rng, c.fencV, 80, 160);
    RefIn& m = c.ref[0];
    m.iRefCost = 11;
    m.mvSX = 4; m.mvSY = -4; m.mvCX = 5; m.mvCY = -3;
    m.costMvStart = mvCostOf(m.mvSX, m.mvSY);
    m.costMvCand = mvCostOf(m.mvCX, m.mvCY);
    copyPlane(c.fencY, m.lumaStart); copyPlane(c.fencU, m.uStart); copyPlane(c.fencV, m.vStart);
    shiftPlane(rng, c.fencY, m.lumaCand, 10);
    shiftPlane(rng, c.fencU, m.uCand, 20);
    shiftPlane(rng, c.fencV, m.vCand, 5);
    const int bw = kPixW[iPixel], bh = kPixH[iPixel];
    const int cw = chroma444 ? bw : bw >> 1, ch = chroma444 ? bh : bh >> 1;
    Weight off;
    int luma = sadPlane(c.fencY, m.lumaCand, bw, bh, off) + m.costMvCand;
    int u = sadPlane(c.fencU, m.uCand, cw, ch, off);
    int v = sadPlane(c.fencV, m.vCand, cw, ch, off);
    int bcostPre;
    switch (level) {
        case 0: bcostPre = luma - 1; break;            // luma >= bcost: chroma skipped
        case 1: bcostPre = luma; break;                // luma == bcost: chroma skipped (strict <)
        case 2: bcostPre = luma + u - 1; break;        // U added, V skipped
        case 3: bcostPre = luma + u; break;            // after U == bcost: V skipped (strict <)
        default: bcostPre = luma + u + v + 1; break;   // both added, candidate wins
    }
    m.startCost = bcostPre + m.iRefCost; // mode1, iPixel<=3 channels subtract it back
    if (iPixel > 3 && !chroma444) { /* bChromaMe false by construction; still valid case */ }
    return c;
}

// Identical-plane tie cases across references.
CaseIn makeTieCase(std::mt19937& rng, int iPixel, int nRef, int refCostPattern, int planeDelta1) {
    CaseIn c;
    c.iPixel = iPixel; c.nRef = nRef; c.mode = 0;
    c.bChromaFlag = true; c.chroma444 = false; c.useSatdDiff = true;
    c.dirCand = 0; c.odir = -1;
    fillPlane(rng, c.fencY, 30, 220);
    fillPlane(rng, c.fencU, 30, 220);
    fillPlane(rng, c.fencV, 30, 220);
    RefIn base;
    base.mvSX = 2; base.mvSY = 3; base.mvCX = 3; base.mvCY = 3;
    base.costMvStart = mvCostOf(2, 3); base.costMvCand = mvCostOf(3, 3);
    base.startCost = 5000;
    shiftPlane(rng, c.fencY, base.lumaStart, 30);
    shiftPlane(rng, c.fencU, base.uStart, 30);
    shiftPlane(rng, c.fencV, base.vStart, 30);
    shiftPlane(rng, c.fencY, base.lumaCand, 4);
    shiftPlane(rng, c.fencU, base.uCand, 4);
    shiftPlane(rng, c.fencV, base.vCand, 4);
    for (int r = 0; r < nRef; ++r) {
        c.ref[r] = base;
        c.ref[r].iRefCost = refCostPattern == 0 ? 5
                            : refCostPattern == 1 ? 20 - 3 * r
                                                  : 5 + 3 * r;
        if (r == 1 && planeDelta1 != 0) {
            // ref1 candidate luma worse by exactly planeDelta1: pin fenc[0] to
            // ref0's candidate sample (SAD contribution 0 for ref0), then put
            // ref1's sample planeDelta1 above it (contribution planeDelta1).
            int idx = 0;
            int c0 = base.lumaCand[idx];
            c.fencY[idx] = uint8_t(c0);
            c.ref[r].lumaCand[idx] = uint8_t(c0 + planeDelta1);
            c.ref[r].iRefCost = c.ref[0].iRefCost - planeDelta1; // totals tie exactly
        }
    }
    return c;
}

// ---------------- packing ----------------
void put(std::vector<uint32_t>& b, uint32_t at, int v) { b[at] = uint32_t(v); }

void packCase(const CaseIn& c, std::vector<uint32_t>& b, uint32_t base) {
    put(b, base + 0, c.nRef); put(b, base + 1, c.iPixel); put(b, base + 2, c.mode);
    put(b, base + 3, c.bChromaFlag ? 1 : 0); put(b, base + 4, c.chroma444 ? 1 : 0);
    put(b, base + 5, c.threshOn ? 1 : 0); put(b, base + 6, c.useSatdDiff ? 1 : 0);
    put(b, base + 7, c.dirCand); put(b, base + 8, c.odir);
    put(b, base + 9, c.threshOn ? c.threshInit : INT_MAX);
    for (int i = 0; i < PLANE; ++i) {
        put(b, base + 32 + i, c.fencY[i]);
        put(b, base + 288 + i, c.fencU[i]);
        put(b, base + 544 + i, c.fencV[i]);
    }
    for (int r = 0; r < 5; ++r) {
        uint32_t rb = base + REF_BASE + uint32_t(r * REF_STRIDE);
        if (r >= c.nRef) continue;
        const RefIn& m = c.ref[r];
        put(b, rb + 0, m.startCost); put(b, rb + 1, m.costMvStart);
        put(b, rb + 2, m.costMvCand); put(b, rb + 3, m.iRefCost);
        put(b, rb + 4, m.mvSX); put(b, rb + 5, m.mvSY);
        put(b, rb + 6, m.mvCX); put(b, rb + 7, m.mvCY);
        for (int pl = 0; pl < 3; ++pl) {
            put(b, rb + 8 + pl * 4 + 0, m.w[pl].enabled ? 1 : 0);
            put(b, rb + 8 + pl * 4 + 1, m.w[pl].scale);
            put(b, rb + 8 + pl * 4 + 2, m.w[pl].denom);
            put(b, rb + 8 + pl * 4 + 3, m.w[pl].offset);
        }
        const uint8_t* planes[6] = {m.lumaStart, m.lumaCand, m.uStart,
                                    m.uCand, m.vStart, m.vCand};
        for (int p = 0; p < 6; ++p)
            for (int i = 0; i < PLANE; ++i)
                put(b, rb + 32 + p * PLANE + i, planes[p][i]);
    }
}

void expectedWords(const CaseIn& c, const CaseOut& o, uint32_t (&w)[OUT_STRIDE]) {
    memset(w, 0, sizeof(w));
    w[0] = uint32_t(o.bestRef); w[1] = uint32_t(o.bestMvX); w[2] = uint32_t(o.bestMvY);
    w[3] = uint32_t(o.bestCost); w[4] = uint32_t(o.bestCostMv);
    w[5] = uint32_t(o.bestRefCost); w[6] = uint32_t(o.threshFinal);
    int earlyMask = 0;
    for (int r = 0; r < c.nRef; ++r) if (o.r[r].early) earlyMask |= (1 << r);
    w[7] = uint32_t(earlyMask);
    for (int r = 0; r < c.nRef; ++r) {
        w[8 + r] = o.r[r].early ? 1 : 0;
        w[13 + r] = uint32_t(o.r[r].chromaMask);
        w[18 + r] = uint32_t(o.r[r].costExcl);
        w[23 + r] = uint32_t(o.r[r].costIncl);
        w[28 + r] = uint32_t(o.r[r].mvX);
        w[33 + r] = uint32_t(o.r[r].mvY);
        w[38 + r] = uint32_t(o.r[r].costMv);
    }
}

} // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        std::fprintf(stderr, "usage: me_multiref_parity <me_multiref.spv>\n");
        return 2;
    }
    std::mt19937 rng(0xC0FFEE11u);
    std::vector<CaseIn> cases;
    // Systematic sweep: every partition x every ref count x variant combos.
    for (int px = 0; px < 7; ++px)
        for (int nr = 1; nr <= 5; ++nr)
            for (int v = 0; v < 16; ++v)
                cases.push_back(makeRandomCase(rng, px, nr, v * 7 + nr));
    // Targeted chroma gates (420 + 444, partitions incl. 16x16 and 8x8).
    for (int level = 0; level < 5; ++level)
        for (int px : {0, 1, 3})
            for (int f444 = 0; f444 <= 1; ++f444)
                cases.push_back(makeGateCase(rng, px, level, f444 != 0));
    // Exact ties across refs, ref-cost orderings, threshold sweeps.
    for (int nr = 2; nr <= 5; ++nr)
        for (int pat = 0; pat < 3; ++pat)
            for (int px : {0, 3})
                cases.push_back(makeTieCase(rng, px, nr, pat, 0));
    // Exact total-cost tie with different ref costs / different SADs (ref0 wins).
    for (int nr = 2; nr <= 5; ++nr)
        for (int px : {0, 3})
            cases.push_back(makeTieCase(rng, px, nr, 0, 1));
    // Weighted denominator sweep (single ref, also via random sweep above).
    for (int denom = 0; denom <= 6; ++denom) {
        CaseIn c = makeRandomCase(rng, 0, 3, 0b0101010);
        for (int r = 0; r < 3; ++r)
            for (int pl = 0; pl < 3; ++pl) {
                c.ref[r].w[pl].enabled = true;
                c.ref[r].w[pl].scale = 32 * (denom + 1);
                c.ref[r].w[pl].denom = denom;
                c.ref[r].w[pl].offset = denom - 3;
            }
        cases.push_back(c);
    }
    // Extremes: all-zero and all-255 planes.
    for (int val : {0, 255}) {
        CaseIn c = makeRandomCase(rng, 3, 5, 0b1111111);
        auto setAll = [&](uint8_t* p) { memset(p, val, PLANE); };
        setAll(c.fencY); setAll(c.fencU); setAll(c.fencV);
        for (int r = 0; r < 5; ++r) {
            setAll(c.ref[r].lumaStart); setAll(c.ref[r].lumaCand);
            setAll(c.ref[r].uStart); setAll(c.ref[r].uCand);
            setAll(c.ref[r].vStart); setAll(c.ref[r].vCand);
        }
        cases.push_back(c);
    }

    Stats st;
    const uint32_t n = uint32_t(cases.size());
    std::vector<uint32_t> inb(size_t(n) * CASE_STRIDE, 0), outb(size_t(n) * OUT_STRIDE);
    std::vector<CaseOut> expected(n);
    for (uint32_t i = 0; i < n; ++i) {
        packCase(cases[i], inb, i * CASE_STRIDE);
        expected[i] = runRef(cases[i], &st);
        st.cases++;
    }

    byteexact::Gpu gpu;
    std::vector<std::vector<uint32_t>> bufs{inb, outb};
    gpu.run(argv[1], bufs, {n}, (n + 63) / 64);

    long mismatches = 0;
    for (uint32_t i = 0; i < n; ++i) {
        uint32_t exp[OUT_STRIDE];
        expectedWords(cases[i], expected[i], exp);
        for (int wdi = 0; wdi < OUT_STRIDE; ++wdi) {
            uint32_t got = bufs[1][size_t(i) * OUT_STRIDE + wdi];
            if (got != exp[wdi]) {
                if (mismatches < 10)
                    std::fprintf(stderr,
                        "case %u word %d: got %d (0x%08x) expected %d (0x%08x) "
                        "[nRef=%d px=%d mode=%d]\n",
                        i, wdi, int32_t(got), got, int32_t(exp[wdi]), exp[wdi],
                        cases[i].nRef, cases[i].iPixel, cases[i].mode);
                mismatches++;
            }
        }
    }
    std::printf("me_multiref_parity: cases=%ld mismatches=%ld\n", st.cases, mismatches);
    std::printf("  chroma U added=%ld both=%ld skipLuma=%ld skipVafterU=%ld\n",
                st.chromaU, st.chromaBoth, st.chromaSkipLuma, st.chromaSkipV);
    std::printf("  thresh earlyExit=%ld dirGateSkip=%ld weightedEvals=%ld tieEvents=%ld\n",
                st.earlyExit, st.dirGateSkip, st.weightedEvals, st.tieEvents);
    std::printf("  winnerByRef=%ld,%ld,%ld,%ld,%ld\n", st.winnerByRef[0],
                st.winnerByRef[1], st.winnerByRef[2], st.winnerByRef[3], st.winnerByRef[4]);
    if (mismatches == 0) {
        // Coverage honesty: fail loudly if a modelled branch never fired.
        bool ok = st.chromaSkipLuma > 0 && st.chromaSkipV > 0 && st.tieEvents > 0 &&
                  st.weightedEvals > 0 && st.earlyExit > 0 && st.dirGateSkip > 0;
        if (!ok) {
            std::printf("FAIL: uncovered branch (skipLuma=%ld skipV=%ld ties=%ld "
                        "early=%ld dirSkip=%ld weighted=%ld)\n",
                        st.chromaSkipLuma, st.chromaSkipV, st.tieEvents,
                        st.earlyExit, st.dirGateSkip, st.weightedEvals);
            return 1;
        }
        std::printf("PASS: %ld cases byte-exact\n", st.cases);
        return 0;
    }
    std::printf("FAIL: %ld word mismatches\n", mismatches);
    return 1;
}
