// Byte-exact parity driver for mvpred_b.comp (B-slice paths of
// common/mvpred.c). The C reference functions below are adapted from
// x264-vulkan/common/mvpred.c (and the dist_scale_factor / map_col helpers
// from common/macroblock.c) with minimal stubs: the cache is modelled at
// 8x8-block granularity (4 slots) and colocated gathers are supplied as
// per-partition fixture values, the same slot model verifyMvPrediction
// uses in dct_parity.cpp. All decision/arithmetic steps are verbatim.

#include "../harness/parity_harness.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <random>
#include <vector>

namespace {

constexpr int D_8x8 = 13, D_16x8 = 14, D_8x16 = 15, D_16x16 = 16;
bool isIntraC(int t) { return t == 0 || t == 1 || t == 2 || t == 3; } // IS_INTRA
int clip3C(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }
int16_t medianC(int a, int b, int c) { // x264_median (base.h)
    int t = (a - b) & ((a - b) >> 31);
    a -= t; b += t;
    b -= (b - c) & ((b - c) >> 31);
    b += (a - b) & ((a - b) >> 31);
    return (int16_t)b;
}
struct V2 { int x = 0, y = 0; };
V2 medianMvC(V2 a, V2 b, V2 c) {
    return {(int)medianC(a.x,b.x,c.x), (int)medianC(a.y,b.y,c.y)}; // x264_median_mv
}

constexpr int INW = 280, OUTW = 144;
constexpr int SENT = 7777;

struct Case {
    int modeDirect = 1;
    int sliceMbaff = 0, mbInterlaced = 0, paramInterlaced = 0;
    int threadsGt1 = 0, mvMaxSpelY = 1000000;
    int mbX = 0, mbY = 0, mbStride = 8, mbXy = 0;
    int fdecDelta0 = 0, fdecDelta1 = 0, fdecPoc = 0;
    int colPoc = 0, colDelta0 = 0, colDelta1 = 0, colField = 0;
    int colType0 = 7, colType1 = 7, colPart0 = 16, colPart1 = 16;
    int partitionCur = 16, fieldLeft = 0;
    int listA = 0, idxA = 0, widthA = 4, refCurA = 0;
    int refA_A = -2, refB_A = -2, refC_A = -2, refTL_A = -2;
    V2 mvA_A{0,0}, mvB_A{0,0}, mvC_A{0,0}, mvTL_A{0,0};
    int cornerRef = -2;
    int trRef[3] = {-2,-2,-2};
    V2 trMv[3]{{0,0},{0,0},{0,0}};
    int spatRef[2][4];
    V2 spatMv[2][4];
    int tempColRefRaw[4] = {0,0,0,0};
    V2 tempColMv[4]{{0,0},{0,0},{0,0},{0,0}};
    int dsf[32] = {};
    int mapCol[18] = {};
    int spatColL1Ref0[4] = {0,0,0,0}, spatColL1Ref1[4] = {0,0,0,0};
    V2 spatColMv0[4]{{0,0},{0,0},{0,0},{0,0}}, spatColMv1[4]{{0,0},{0,0},{0,0},{0,0}};
    int rbList = 0, rbRef = 0, rbIsB = 1, rbCacheRef12 = -2;
    V2 rbBdirMv{0,0};
    int rbHaveLowres = 0, rbLowresIdx = 0, rbBframe = 0;
    V2 rbLowresMv{0,0};
    int rbNbValid[4] = {-1,-1,-1,-1}, rbNbField[4] = {0,0,0,0};
    V2 rbNbMvMbaff[4]{{0,0},{0,0},{0,0},{0,0}}, rbNbMvPlain[4]{{0,0},{0,0},{0,0},{0,0}};
    int rbTempEnabled = 0, rbCurPoc = 0, rbRefPoc = 0, rbInvRefPoc = 0;
    int rbHasRight = 0, rbHasBottom = 0;
    V2 rbMv16[3]{{0,0},{0,0},{0,0}};
    int dsfPoc0 = 0, dsfPoc1 = 0, dsfCurPoc = 0, dsfWeighted = 0;
    int mapNCol = 0, mapNList0 = 0;
    int mapPocList0[16] = {}, mapColPoc[16] = {};
    int bChangedNonnull = 1, priorDirectPartition = 0;
    V2 priorDirectMv[2][4]{}; int priorDirectRef[2][4] = {};
    int spatBInterlaced = 0;
    Case() { for (auto& l : spatRef) for (auto& v : l) v = -2; }
    int fdecDeltaPocAt() const { // i_delta_poc[MB_INTERLACED & i_mb_y & 1]
        return (mbInterlaced & mbY & 1) ? fdecDelta1 : fdecDelta0;
    }
};

struct Coverage {
    long tempRet0Map = 0, tempRet0Thread = 0, tempOk = 0, tempIntraPart = 0;
    long spatBothNeg = 0, spatZeroed = 0, spatEarlyAllZero = 0, spatRet0Thread = 0;
    long dispChangedP3Only = 0, dispChangedP12 = 0, dispUnchangedNoCopy = 0, dispNone = 0;
    long dsfTdZero = 0, rbLowres = 0, rbTempClip = 0, predAMbaffTr = 0;
};

// colocated derivation: mvpred.c temporal lines 195-229 / spatial 343-372.
struct ColCtx { int type0, type1, part0, part1, partition, preshift, postshift, offset, yshift; };
ColCtx deriveColC(const Case& c, bool useBranch, bool temporal) {
    ColCtx r{c.colType0, c.colType0, c.colPart0, c.colPart0, c.colPart0,
             c.mbInterlaced, c.mbInterlaced, 1, 1};
    if (useBranch && c.colField != c.mbInterlaced) {
        if (c.mbInterlaced) {
            r.type0 = c.colType0; r.type1 = c.colType1;
            r.part0 = c.colPart0; r.part1 = c.colPart1;
            if (temporal) { r.preshift = 0; r.yshift = 0; }
            r.partition = ((isIntraC(r.type0) || r.part0 == D_16x16) &&
                           (isIntraC(r.type1) || r.part1 == D_16x16) && r.part0 != D_8x8)
                              ? D_16x8 : D_8x8;
        } else {
            int curPoc = c.fdecPoc + c.fdecDeltaPocAt();
            int colParity = std::abs(c.colPoc + c.colDelta0 - curPoc) >=
                            std::abs(c.colPoc + c.colDelta1 - curPoc) ? 1 : 0;
            r.type0 = r.type1 = colParity ? c.colType1 : c.colType0;
            r.part0 = r.part1 = colParity ? c.colPart1 : c.colPart0;
            if (temporal) { r.preshift = 1; r.yshift = 2; }
            r.partition = r.part0;
        }
        if (temporal) r.offset = 0;
    }
    return r;
}

// x264_mb_predict_mv (mvpred.c:30-127)
V2 predictMvC(const Case& c, Coverage& cov) {
    int i_refc = c.refC_A; V2 mv_c = c.mvC_A;
    if (((c.idxA & 3) >= 2 + (c.widthA & 1)) || i_refc == -2) {
        i_refc = c.refTL_A; mv_c = c.mvTL_A;
        if (c.sliceMbaff && c.cornerRef != -2 && c.fieldLeft != c.mbInterlaced) {
            if (c.idxA == 2) { mv_c = c.trMv[0]; i_refc = c.trRef[0]; cov.predAMbaffTr++; }
            else if (c.idxA == 8) { mv_c = c.trMv[1]; i_refc = c.trRef[1]; cov.predAMbaffTr++; }
            else if (c.idxA == 10) { mv_c = c.trMv[2]; i_refc = c.trRef[2]; cov.predAMbaffTr++; }
        }
    }
    if (c.partitionCur == D_16x8) {
        if (c.idxA == 0) { if (c.refB_A == c.refCurA) return c.mvB_A; }
        else { if (c.refA_A == c.refCurA) return c.mvA_A; }
    } else if (c.partitionCur == D_8x16) {
        if (c.idxA == 0) { if (c.refA_A == c.refCurA) return c.mvA_A; }
        else { if (i_refc == c.refCurA) return mv_c; }
    }
    int i_count = (c.refA_A == c.refCurA) + (c.refB_A == c.refCurA) + (i_refc == c.refCurA);
    if (i_count > 1) return medianMvC(c.mvA_A, c.mvB_A, mv_c);
    if (i_count == 1) {
        if (c.refA_A == c.refCurA) return c.mvA_A;
        if (c.refB_A == c.refCurA) return c.mvB_A;
        return mv_c;
    }
    if (c.refB_A == -2 && i_refc == -2 && c.refA_A != -2) return c.mvA_A;
    return medianMvC(c.mvA_A, c.mvB_A, mv_c);
}

// x264_mb_predict_mv_16x16 (mvpred.c:129-163) on spat neighbours of listA
V2 predictMv16C(const Case& c) {
    int l = c.listA;
    int i_refc = c.spatRef[l][2]; V2 mv_c = c.spatMv[l][2];
    if (i_refc == -2) { i_refc = c.spatRef[l][3]; mv_c = c.spatMv[l][3]; }
    int i_ref = c.refCurA;
    int i_count = (c.spatRef[l][0] == i_ref) + (c.spatRef[l][1] == i_ref) + (i_refc == i_ref);
    if (i_count > 1) return medianMvC(c.spatMv[l][0], c.spatMv[l][1], mv_c);
    if (i_count == 1) {
        if (c.spatRef[l][0] == i_ref) return c.spatMv[l][0];
        if (c.spatRef[l][1] == i_ref) return c.spatMv[l][1];
        return mv_c;
    }
    if (c.spatRef[l][1] == -2 && i_refc == -2 && c.spatRef[l][0] != -2) return c.spatMv[l][0];
    return medianMvC(c.spatMv[l][0], c.spatMv[l][1], mv_c);
}

struct TempOut { int ret; ColCtx ctx; int ref0[4]; V2 mv0[4], mv1[4]; int iref[4]; };
// mb_predict_mv_direct16x16_temporal (mvpred.c:183-287), cache at 8x8 slots.
TempOut temporalC(const Case& c, Coverage& cov) {
    TempOut o; o.ctx = deriveColC(c, c.paramInterlaced != 0, true);
    for (int p = 0; p < 4; p++) { o.ref0[p] = SENT; o.mv0[p] = {SENT,SENT}; o.mv1[p] = {SENT,SENT}; o.iref[p] = SENT; }
    o.ret = 1;
    int max_i8 = (D_16x16 - o.ctx.partition) + 1;
    int step = (o.ctx.partition == D_16x8) + 1;
    for (int i8 = 0; i8 < max_i8; i8 += step) {
        int y8 = i8 >> 1;
        if (isIntraC(y8 == 0 ? o.ctx.type0 : o.ctx.type1)) {
            cov.tempIntraPart++;
            o.ref0[i8] = 0; o.mv0[i8] = {0,0}; o.mv1[i8] = {0,0};
            continue;
        }
        int i_ref1_ref = c.tempColRefRaw[i8];
        int i_ref = (c.mapCol[(i_ref1_ref >> o.ctx.preshift) + 2] * (1 << o.ctx.postshift))
                  + (o.ctx.offset & i_ref1_ref & c.mbInterlaced);
        o.iref[i8] = i_ref;
        if (i_ref >= 0) {
            int dist_scale_factor = c.dsf[i_ref];
            int mv_y = (c.tempColMv[i8].y * (1 << o.ctx.yshift)) / 2;
            int l0x = (dist_scale_factor * c.tempColMv[i8].x + 128) >> 8;
            int l0y = (dist_scale_factor * mv_y + 128) >> 8;
            if (c.threadsGt1 && (l0y > c.mvMaxSpelY || l0y - mv_y > c.mvMaxSpelY)) {
                cov.tempRet0Thread++; o.ret = 0; return o;
            }
            o.ref0[i8] = i_ref;
            o.mv0[i8] = {(int16_t)l0x, (int16_t)l0y};
            o.mv1[i8] = {(int16_t)(l0x - c.tempColMv[i8].x), (int16_t)(l0y - mv_y)};
        } else { cov.tempRet0Map++; o.ret = 0; return o; }
    }
    cov.tempOk++;
    return o;
}

struct SpatOut { int ret; ColCtx ctx; int refInit[2]; V2 mvInit[2]; int refP[2][4]; V2 mvP[2][4]; };
// mb_predict_mv_direct16x16_spatial(h, b_interlaced) (mvpred.c:289-441)
SpatOut spatialC(const Case& c, Coverage& cov) {
    SpatOut o; o.ctx = deriveColC(c, c.spatBInterlaced != 0, false);
    for (int l = 0; l < 2; l++) {
        int i_refc = c.spatRef[l][2]; V2 mv_c = c.spatMv[l][2];
        if (i_refc == -2) { i_refc = c.spatRef[l][3]; mv_c = c.spatMv[l][3]; }
        int i_ref = (int)std::min({(unsigned)c.spatRef[l][0], (unsigned)c.spatRef[l][1], (unsigned)i_refc});
        if (i_ref < 0) { o.refInit[l] = -1; o.mvInit[l] = {0,0}; }
        else {
            o.refInit[l] = i_ref;
            int i_count = (c.spatRef[l][0]==i_ref) + (c.spatRef[l][1]==i_ref) + (i_refc==i_ref);
            if (i_count > 1) o.mvInit[l] = medianMvC(c.spatMv[l][0], c.spatMv[l][1], mv_c);
            else if (c.spatRef[l][0] == i_ref) o.mvInit[l] = c.spatMv[l][0];
            else if (c.spatRef[l][1] == i_ref) o.mvInit[l] = c.spatMv[l][1];
            else o.mvInit[l] = mv_c;
        }
        for (int p = 0; p < 4; p++) { o.refP[l][p] = o.refInit[l]; o.mvP[l][p] = o.mvInit[l]; }
    }
    if ((o.refInit[0] & 0x80) && (o.refInit[1] & 0x80)) { // (M16(ref)&0x8080)==0x8080
        cov.spatBothNeg++;
        for (int p = 0; p < 4; p++) { o.refP[0][p] = 0; o.refP[1][p] = 0; }
        o.ret = 1; return o;
    }
    if (c.threadsGt1 && (o.mvInit[0].y > c.mvMaxSpelY || o.mvInit[1].y > c.mvMaxSpelY)) {
        cov.spatRet0Thread++; o.ret = 0; return o;
    }
    bool allZero = o.mvInit[0].x==0 && o.mvInit[0].y==0 && o.mvInit[1].x==0 && o.mvInit[1].y==0; // !M64(mv)
    if (allZero || (!c.spatBInterlaced && isIntraC(o.ctx.type0)) || (o.refInit[0] && o.refInit[1])) {
        if (allZero) cov.spatEarlyAllZero++;
        o.ret = 1; return o;
    }
    int max_i8 = (D_16x16 - o.ctx.partition) + 1;
    int step = (o.ctx.partition == D_16x8) + 1;
    for (int i8 = 0; i8 < max_i8; i8 += step) {
        int y8 = i8 >> 1;
        if (c.spatBInterlaced && isIntraC(y8 == 0 ? o.ctx.type0 : o.ctx.type1)) continue;
        int idx;
        if (c.spatColL1Ref0[i8] == 0) idx = 0;
        else if (c.spatColL1Ref0[i8] < 0 && c.spatColL1Ref1[i8] == 0) idx = 1;
        else continue;
        V2 cmv = idx == 0 ? c.spatColMv0[i8] : c.spatColMv1[i8];
        if (std::abs(cmv.x) <= 1 && std::abs(cmv.y) <= 1) {
            cov.spatZeroed++;
            if (o.refInit[0] == 0) o.mvP[0][i8] = {0,0};
            if (o.refInit[1] == 0) o.mvP[1][i8] = {0,0};
        }
    }
    o.ret = 1; return o;
}

// x264_mb_predict_mv_ref16x16 (mvpred.c:518-607)
void ref16C(const Case& c, Coverage& cov, V2 mvc[9], int& i_mvc) {
    int i = 0;
    if (c.rbIsB && c.rbCacheRef12 == c.rbRef) mvc[i++] = c.rbBdirMv;
    if (c.rbRef == 0 && c.rbHaveLowres) {
        if (c.rbLowresIdx <= c.rbBframe) {
            if (c.rbLowresMv.x != 0x7fff) {
                cov.rbLowres++;
                mvc[i++] = {(int16_t)(((c.rbLowresMv.x * 2) & 0xfffeffff) & 0xffff),
                            (int16_t)(((c.rbLowresMv.x * 2) & 0xfffeffff) >> 16)};
                // note: components packed as M32 then masked; recompute properly below
                i--;
                uint32_t m = (uint32_t)(c.rbLowresMv.x * 2) & 0xfffeffffu;
                // M32(lowres)*2: x2 applies to the packed 32-bit value, i.e.
                // componentwise *2 without cross-carry in x264 only because
                // values are int16 and the mask clears the carry bit.
                m = ((uint32_t)(uint16_t)(c.rbLowresMv.x * 2) & 0xfffeu) |
                    (((uint32_t)(uint16_t)(c.rbLowresMv.y * 2)) << 16);
                mvc[i++] = {(int16_t)(uint16_t)m, (int16_t)(uint16_t)(m >> 16)};
            }
        }
    }
    for (int n = 0; n < 4; n++) {
        if (c.sliceMbaff) {
            if (c.rbNbValid[n] >= 0) {
                int shift = 1 + c.mbInterlaced - c.rbNbField[n];
                mvc[i++] = {c.rbNbMvMbaff[n].x, (int16_t)((c.rbNbMvMbaff[n].y * 2) >> shift)};
            }
        } else {
            mvc[i++] = c.rbNbMvPlain[n];
        }
    }
    if (c.rbTempEnabled) {
        int scale = (c.rbCurPoc - c.rbRefPoc) * c.rbInvRefPoc;
        for (int n = 0; n < 3; n++) {
            if (n == 1 && !c.rbHasRight) continue;
            if (n == 2 && !c.rbHasBottom) continue;
            int vx = clip3C((c.rbMv16[n].x * scale + 128) >> 8, -32768, 32767);
            int vy = clip3C((c.rbMv16[n].y * scale + 128) >> 8, -32768, 32767);
            if (vx != ((c.rbMv16[n].x * scale + 128) >> 8) || vy != ((c.rbMv16[n].y * scale + 128) >> 8))
                cov.rbTempClip++;
            mvc[i++] = {vx, vy};
        }
    }
    i_mvc = i;
}

// x264_macroblock_bipred_init core (macroblock.c:1896-1921)
void dsfHelperC(const Case& c, Coverage& cov, int& dsf, int& bip) {
    int td = clip3C(c.dsfPoc1 - c.dsfPoc0, -128, 127);
    if (td == 0) { cov.dsfTdZero++; dsf = 256; bip = 32; return; }
    int tb = clip3C(c.dsfCurPoc - c.dsfPoc0, -128, 127);
    int tx = (16384 + (std::abs(td) >> 1)) / td;
    dsf = clip3C((tb * tx + 32) >> 6, -1024, 1023);
    int d2 = dsf >> 2;
    bip = (c.dsfWeighted && d2 >= -64 && d2 <= 128) ? 64 - d2 : 32;
}

// map_col_to_list0 construction (macroblock.c:443-455)
int mapColC(const Case& c, int col) {
    if (col < 0) return col;
    if (col >= c.mapNCol) return SENT;
    int poc = c.mapColPoc[col];
    for (int j = 0; j < c.mapNList0; j++)
        if (c.mapPocList0[j] == poc) return j;
    return -2;
}

// ---- expected output words ----------------------------------------------
std::array<int, OUTW> expected(const Case& c, Coverage& cov) {
    std::array<int, OUTW> o{}; o.fill(0);
    V2 pa = predictMvC(c, cov);
    o[0] = pa.x; o[1] = pa.y;
    V2 p16 = predictMv16C(c);
    o[2] = p16.x; o[3] = p16.y;

    SpatOut sp = spatialC(c, cov);
    TempOut te = temporalC(c, cov);

    o[4] = sp.mvInit[0].x; o[5] = sp.mvInit[0].y;
    o[6] = sp.mvInit[1].x; o[7] = sp.mvInit[1].y;
    o[8] = sp.refInit[0]; o[9] = sp.refInit[1];

    o[10] = te.ret; o[11] = te.ctx.partition;
    o[12] = te.ctx.preshift; o[13] = te.ctx.postshift; o[14] = te.ctx.offset; o[15] = te.ctx.yshift;
    for (int p = 0; p < 4; p++) {
        o[16+p] = te.ref0[p]; o[20+p] = te.iref[p];
        o[56+p*2] = te.mv0[p].x; o[57+p*2] = te.mv0[p].y;
        o[64+p*2] = te.mv1[p].x; o[65+p*2] = te.mv1[p].y;
        o[72+p] = 1;
    }
    o[30] = sp.ret; o[31] = sp.ctx.partition;
    for (int p = 0; p < 4; p++) {
        o[32+p] = sp.refP[0][p]; o[36+p] = sp.refP[1][p];
        o[40+p*2] = sp.mvP[0][p].x; o[41+p*2] = sp.mvP[0][p].y;
        o[48+p*2] = sp.mvP[1][p].x; o[49+p*2] = sp.mvP[1][p].y;
    }

    // dispatcher (mvpred.c:454-516)
    int dispRet = 0, changedOut = -99999;
    int finalPart = c.partitionCur, dirPart = c.priorDirectPartition;
    V2 dirMv[2][4]; int dirRef[2][4];
    for (int l = 0; l < 2; l++) for (int p = 0; p < 4; p++) {
        dirMv[l][p] = c.priorDirectMv[l][p]; dirRef[l][p] = c.priorDirectRef[l][p];
    }
    if (c.modeDirect == 0) {
        cov.dispNone++;
    } else {
        bool avail; int part;
        V2 cacheMv[2][4]; int cacheRef[2][4];
        if (c.modeDirect == 1) {
            avail = te.ret == 1; part = te.ctx.partition;
            for (int p = 0; p < 4; p++) {
                cacheRef[0][p] = te.ref0[p]; cacheRef[1][p] = 1;
                cacheMv[0][p] = te.mv0[p]; cacheMv[1][p] = te.mv1[p];
            }
        } else {
            avail = sp.ret == 1; part = sp.ctx.partition;
            for (int p = 0; p < 4; p++) {
                cacheRef[0][p] = sp.refP[0][p]; cacheRef[1][p] = sp.refP[1][p];
                cacheMv[0][p] = sp.mvP[0][p]; cacheMv[1][p] = sp.mvP[1][p];
            }
        }
        finalPart = part;
        auto differsMv = [](V2 a, V2 b) { return a.x != b.x || a.y != b.y; };
        int changed = 0;
        bool doCheck = c.bChangedNonnull && avail;
        if (doCheck) {
            changed = differsMv(dirMv[0][0], cacheMv[0][0]) | differsMv(dirMv[1][0], cacheMv[1][0])
                    | (dirRef[0][0] ^ cacheRef[0][0]) | (dirRef[1][0] ^ cacheRef[1][0]);
            changed = changed != 0;
            if (!changed && part != D_16x16) {
                changed = differsMv(dirMv[0][3], cacheMv[0][3]) | differsMv(dirMv[1][3], cacheMv[1][3])
                        | (dirRef[0][3] != cacheRef[0][3]) | (dirRef[1][3] != cacheRef[1][3]);
                if (changed) cov.dispChangedP3Only++;
            }
            if (!changed && part == D_8x8) {
                changed = differsMv(dirMv[0][1], cacheMv[0][1]) | differsMv(dirMv[1][1], cacheMv[1][1])
                        | differsMv(dirMv[0][2], cacheMv[0][2]) | differsMv(dirMv[1][2], cacheMv[1][2])
                        | (dirRef[0][1] != cacheRef[0][1]) | (dirRef[1][1] != cacheRef[1][1])
                        | (dirRef[0][2] != cacheRef[0][2]) | (dirRef[1][2] != cacheRef[1][2]);
                if (changed) cov.dispChangedP12++;
            }
            changedOut = changed;
            if (!changed) { cov.dispUnchangedNoCopy++; dispRet = avail ? 1 : 0; }
        }
        if (!(c.bChangedNonnull && avail && changedOut == 0)) {
            if (avail) {
                for (int l = 0; l < 2; l++) for (int p = 0; p < 4; p++) {
                    dirMv[l][p] = cacheMv[l][p]; dirRef[l][p] = cacheRef[l][p];
                }
                dirPart = part;
            }
            dispRet = avail ? 1 : 0;
        }
    }
    o[76] = dispRet; o[77] = changedOut; o[78] = finalPart; o[79] = dirPart;
    for (int l = 0; l < 2; l++) for (int p = 0; p < 4; p++) {
        o[80 + l*4+p] = dirRef[l][p];
        o[88 + (l*4+p)*2] = dirMv[l][p].x; o[89 + (l*4+p)*2] = dirMv[l][p].y;
    }

    V2 mvc[9]; for (auto& v : mvc) v = {31337, 31337};
    int cnt = 0; ref16C(c, cov, mvc, cnt);
    o[104] = cnt;
    for (int i = 0; i < 9; i++) { o[105+i*2] = mvc[i].x; o[106+i*2] = mvc[i].y; }

    int dsf, bip; dsfHelperC(c, cov, dsf, bip);
    o[123] = dsf; o[124] = bip;
    for (int col = -2; col <= 15; col++) o[125 + col + 2] = mapColC(c, col);
    return o;
}

// ---- packing -------------------------------------------------------------
void pack(const Case& c, uint32_t* w) {
    auto P = [&](int i, int v) { w[i] = (uint32_t)v; };
    P(0, c.modeDirect); P(1, c.sliceMbaff); P(2, c.mbInterlaced); P(3, c.paramInterlaced);
    P(4, c.threadsGt1); P(5, c.mvMaxSpelY);
    P(6, c.mbX); P(7, c.mbY); P(8, c.mbStride); P(9, c.mbXy);
    P(10, c.fdecDelta0); P(11, c.fdecDelta1); P(12, c.fdecPoc);
    P(13, c.colPoc); P(14, c.colDelta0); P(15, c.colDelta1); P(16, c.colField);
    P(17, c.colType0); P(18, c.colType1); P(19, c.colPart0); P(20, c.colPart1);
    P(21, c.partitionCur); P(22, c.fieldLeft);
    P(23, c.listA); P(24, c.idxA); P(25, c.widthA); P(26, c.refCurA);
    P(27, c.refA_A); P(28, c.refB_A); P(29, c.refC_A); P(30, c.refTL_A);
    P(31, c.mvA_A.x); P(32, c.mvA_A.y); P(33, c.mvB_A.x); P(34, c.mvB_A.y);
    P(35, c.mvC_A.x); P(36, c.mvC_A.y); P(37, c.mvTL_A.x); P(38, c.mvTL_A.y);
    P(39, c.cornerRef);
    P(40, c.trRef[0]); P(41, c.trRef[1]); P(42, c.trRef[2]);
    P(43, c.trMv[0].x); P(44, c.trMv[0].y); P(45, c.trMv[1].x); P(46, c.trMv[1].y);
    P(47, c.trMv[2].x); P(48, c.trMv[2].y);
    for (int l = 0; l < 2; l++) {
        for (int n = 0; n < 4; n++) P(49 + l*4+n, c.spatRef[l][n]);
        for (int n = 0; n < 4; n++) { P(57 + l*8+n*2, c.spatMv[l][n].x); P(58 + l*8+n*2, c.spatMv[l][n].y); }
    }
    for (int p = 0; p < 4; p++) { P(73+p, c.tempColRefRaw[p]); P(77+p*2, c.tempColMv[p].x); P(78+p*2, c.tempColMv[p].y); }
    for (int i = 0; i < 32; i++) P(85+i, c.dsf[i]);
    for (int i = 0; i < 18; i++) P(117+i, c.mapCol[i]);
    for (int p = 0; p < 4; p++) {
        P(135+p, c.spatColL1Ref0[p]); P(139+p, c.spatColL1Ref1[p]);
        P(143+p*2, c.spatColMv0[p].x); P(144+p*2, c.spatColMv0[p].y);
        P(151+p*2, c.spatColMv1[p].x); P(152+p*2, c.spatColMv1[p].y);
    }
    P(159, c.rbList); P(160, c.rbRef); P(161, c.rbIsB); P(162, c.rbCacheRef12);
    P(163, c.rbBdirMv.x); P(164, c.rbBdirMv.y);
    P(165, c.rbHaveLowres); P(166, c.rbLowresIdx); P(167, c.rbBframe);
    P(169, c.rbLowresMv.x); P(170, c.rbLowresMv.y);
    for (int n = 0; n < 4; n++) {
        P(171+n, c.rbNbValid[n]); P(175+n, c.rbNbField[n]);
        P(179+n*2, c.rbNbMvMbaff[n].x); P(180+n*2, c.rbNbMvMbaff[n].y);
        P(187+n*2, c.rbNbMvPlain[n].x); P(188+n*2, c.rbNbMvPlain[n].y);
    }
    P(195, c.rbTempEnabled); P(196, c.rbCurPoc); P(197, c.rbRefPoc); P(198, c.rbInvRefPoc);
    P(199, c.rbHasRight); P(200, c.rbHasBottom);
    for (int n = 0; n < 3; n++) { P(201+n*2, c.rbMv16[n].x); P(202+n*2, c.rbMv16[n].y); }
    P(207, c.dsfPoc0); P(208, c.dsfPoc1); P(209, c.dsfCurPoc); P(210, c.dsfWeighted);
    P(211, c.mapNCol); P(212, c.mapNList0);
    for (int i = 0; i < 16; i++) { P(213+i, c.mapPocList0[i]); P(229+i, c.mapColPoc[i]); }
    P(245, c.bChangedNonnull); P(246, c.priorDirectPartition);
    for (int l = 0; l < 2; l++) for (int p = 0; p < 4; p++) {
        P(247 + (l*4+p)*2, c.priorDirectMv[l][p].x); P(248 + (l*4+p)*2, c.priorDirectMv[l][p].y);
        P(263 + l*4+p, c.priorDirectRef[l][p]);
    }
    P(271, c.spatBInterlaced);
}

// ---- fixtures -------------------------------------------------------------
std::mt19937 rng(0xB5EED105u);
int pickRef() {
    static const int pool[] = {-2,-1,0,0,1,2,3,5,15};
    return pool[rng() % (sizeof(pool)/sizeof(pool[0]))];
}
int pickMv() {
    static const int pool[] = {0,1,-1,2,-2,3,-3,31,-32,33,64,-65,127,-128,255,-256,
                               -32768,32767,-32767,32766,1024,-1024};
    if ((rng() & 3) == 0) return (int)(int16_t)(rng() & 0xffff);
    return pool[rng() % (sizeof(pool)/sizeof(pool[0]))];
}
int pickSmallMv() { // colocated zero-flag boundary pool
    static const int pool[] = {-32768,-2,-1,0,1,2,32767};
    return pool[rng() % (sizeof(pool)/sizeof(pool[0]))];
}
V2 pickV2() { return {pickMv(), pickMv()}; }

Case makeCase(int i) {
    Case c;
    int cat = i % 8;
    c.modeDirect = (int)(rng() % 4);
    c.spatBInterlaced = c.modeDirect == 3 ? 1 : 0;
    c.sliceMbaff = (rng() & 1);
    c.mbInterlaced = (rng() & 1);
    c.paramInterlaced = (rng() & 1);
    c.colField = (rng() & 1);
    c.mbX = (int)(rng() % 8);
    c.mbY = (int)(2 * (rng() % 3)); // even: see README parity-row note
    c.mbXy = c.mbX + c.mbStride * c.mbY;
    c.fdecPoc = (int)(rng() % 64) - 32;
    c.colPoc = c.fdecPoc + (int)(rng() % 33) - 16;
    c.fdecDelta0 = (int)(rng() % 9) - 4; c.fdecDelta1 = (int)(rng() % 9) - 4;
    c.colDelta0 = (int)(rng() % 9) - 4; c.colDelta1 = (int)(rng() % 9) - 4;
    if (cat == 4) { // force colParity branch distances: equal / one-sided
        c.colDelta0 = c.colDelta1 = (int)(rng() % 5) - 2;
    }
    static const int types[] = {0,1,2,3,4,7,8,12,17,18};
    static const int parts[] = {13,14,15,16,13,16};
    c.colType0 = types[rng() % 10]; c.colType1 = types[rng() % 10];
    c.colPart0 = parts[rng() % 6]; c.colPart1 = parts[rng() % 6];
    if (cat == 5) { // temporal intra partitions
        c.colType0 = (rng() & 1) ? 0 : 2; c.colType1 = (rng() & 1) ? 8 : 1;
    }
    c.partitionCur = parts[rng() % 6];
    c.fieldLeft = (rng() & 1);
    c.listA = (int)(rng() & 1);
    static const int idxs[] = {0,1,2,3,4,5,8,10,12};
    c.idxA = idxs[rng() % 9];
    c.widthA = (rng() & 1) ? 4 : 2;
    c.refCurA = pickRef() == -2 ? 0 : pickRef();
    c.refA_A = pickRef(); c.refB_A = pickRef(); c.refC_A = pickRef(); c.refTL_A = pickRef();
    c.mvA_A = pickV2(); c.mvB_A = pickV2(); c.mvC_A = pickV2(); c.mvTL_A = pickV2();
    c.cornerRef = pickRef();
    for (int n = 0; n < 3; n++) { c.trRef[n] = pickRef(); c.trMv[n] = pickV2(); }
    if (cat == 6) { // MBAFF topright slots exercised
        c.sliceMbaff = 1; c.cornerRef = 0; c.fieldLeft = c.mbInterlaced ^ 1;
        c.idxA = (int)(rng() % 3) == 0 ? 2 : ((rng() & 1) ? 8 : 10);
        c.refC_A = -2;
    }
    for (int l = 0; l < 2; l++) for (int n = 0; n < 4; n++) {
        c.spatRef[l][n] = pickRef(); c.spatMv[l][n] = pickV2();
    }
    if (cat == 7) { // spatial zero / both-negative neighbours
        for (int n = 0; n < 4; n++) {
            c.spatRef[0][n] = (rng() & 1) ? -2 : -1;
            c.spatRef[1][n] = (rng() & 1) ? -1 : -2;
        }
        if (rng() & 1) for (int n = 0; n < 4; n++) { c.spatMv[0][n] = {0,0}; c.spatMv[1][n] = {0,0}; }
    }
    if ((i % 9) == 0) { // spatial all-zero early return (!M64(mv) in C)
        for (int n = 0; n < 4; n++) {
            c.spatMv[0][n] = {0,0}; c.spatMv[1][n] = {0,0};
            c.spatRef[0][n] = 0; c.spatRef[1][n] = n == 0 ? 0 : -2;
        }
    }
    for (int p = 0; p < 4; p++) {
        c.tempColRefRaw[p] = (int)(rng() % 18) - 2; // -2..15
        c.tempColMv[p] = {pickMv(), pickMv()};
        c.spatColL1Ref0[p] = pickRef() < 0 ? pickRef() : (int)(rng() % 3);
        c.spatColL1Ref1[p] = pickRef() < 0 ? pickRef() : (int)(rng() % 3);
        c.spatColMv0[p] = {pickSmallMv(), pickSmallMv()};
        c.spatColMv1[p] = {pickSmallMv(), pickSmallMv()};
    }
    static const int dsfPool[] = {-1024,-1023,-256,-255,-128,-1,0,1,32,127,128,255,256,1023,1022};
    for (int k = 0; k < 32; k++) c.dsf[k] = (rng() & 3) ? dsfPool[rng() % 15] : (int)(rng() % 2048) - 1024;
    c.mapCol[0] = -2; c.mapCol[1] = -1;
    for (int k = 0; k < 16; k++) c.mapCol[2+k] = (int)(rng() % 5) - 2; // -2..2
    if (cat == 1) { // assure some negative temporal maps
        for (int p = 0; p < 4; p++) c.mapCol[2 + (c.tempColRefRaw[p] > 0 ? c.tempColRefRaw[p] : 0)] = -2;
    }
    c.threadsGt1 = (cat == 2) ? 1 : (int)(rng() & 1);
    if (cat == 2) c.mvMaxSpelY = (int)(rng() % 3000) - 500; // guard boundary fuzz
    else c.mvMaxSpelY = 1000000 - (int)(rng() % 1000);
    // ref16x16 candidates
    c.rbList = (int)(rng() & 1); c.rbRef = (int)(rng() % 4);
    c.rbIsB = (rng() & 1); c.rbCacheRef12 = (rng() & 1) ? c.rbRef : pickRef();
    c.rbBdirMv = pickV2();
    c.rbHaveLowres = (rng() & 1);
    c.rbBframe = (int)(rng() % 4);
    c.rbLowresIdx = (int)(rng() % 6) - 1;
    c.rbLowresMv = (rng() % 5 == 0) ? V2{0x7fff, pickMv()} : pickV2();
    for (int n = 0; n < 4; n++) {
        c.rbNbValid[n] = (rng() & 1) ? (int)(rng() % 100) : -1;
        c.rbNbField[n] = (rng() & 1);
        c.rbNbMvMbaff[n] = pickV2(); c.rbNbMvPlain[n] = pickV2();
    }
    c.rbTempEnabled = (rng() & 1);
    c.rbCurPoc = (int)(rng() % 200) - 100;
    c.rbRefPoc = (int)(rng() % 200) - 100;
    c.rbInvRefPoc = (int)(rng() % 65) - 32;
    if (cat == 3) { c.rbInvRefPoc = (rng() & 1) ? 255 : -255; c.rbTempEnabled = 1; } // clip3 extremes
    c.rbHasRight = (rng() & 1); c.rbHasBottom = (rng() & 1);
    for (int n = 0; n < 3; n++) c.rbMv16[n] = pickV2();
    // dsf helper
    c.dsfPoc0 = (int)(rng() % 400) - 200;
    c.dsfPoc1 = c.dsfPoc0 + (cat == 0 ? 0 : (int)(rng() % 601) - 300);
    c.dsfCurPoc = (int)(rng() % 400) - 200;
    c.dsfWeighted = (rng() & 1);
    // map_col helper: POC lists with duplicates
    c.mapNCol = (int)(rng() % 17); c.mapNList0 = (int)(rng() % 17);
    for (int k = 0; k < 16; k++) {
        c.mapPocList0[k] = (int)(rng() % 5);
        c.mapColPoc[k] = (int)(rng() % 5);
    }
    // dispatcher prior direct cache: sometimes exactly the would-be cache is
    // seeded by the expected() run itself in a second pass; here random +
    // occasional all-zero/equal-to-each-other patterns.
    c.bChangedNonnull = (rng() & 3) != 0;
    c.priorDirectPartition = parts[rng() % 6];
    for (int l = 0; l < 2; l++) for (int p = 0; p < 4; p++) {
        c.priorDirectMv[l][p] = pickV2();
        c.priorDirectRef[l][p] = pickRef();
    }
    if ((i % 5) == 0) { // zero prior cache: 'unchanged' when prediction is zero
        for (int l = 0; l < 2; l++) for (int p = 0; p < 4; p++) {
            c.priorDirectMv[l][p] = {0,0}; c.priorDirectRef[l][p] = 0;
        }
    }
    return c;
}

} // namespace

int main(int argc, char** argv) {
    if (argc != 2) { std::cerr << "usage: mvpred_b_parity <mvpred_b.spv>\n"; return 2; }
    constexpr int NCASES = 8000;
    std::vector<Case> cases;
    cases.reserve(NCASES);
    for (int i = 0; i < NCASES; i++) cases.push_back(makeCase(i));

    // Seed some dispatcher cases so prior direct cache equals the chosen
    // path's cache (unchanged/no-copy branch) and differs only at p3/p1/p2.
    {
        Coverage cov0;
        for (int i = 0; i < NCASES; i += 7) {
            Case& c = cases[i];
            if (c.modeDirect == 0) continue;
            std::array<int, OUTW> e = expected(c, cov0);
            // copy chosen-path cache from expected words into prior cache
            bool avail = e[76] != 0 || true; // use path outputs regardless of prior
            (void)avail;
            if (c.modeDirect == 1) {
                for (int p = 0; p < 4; p++) {
                    c.priorDirectRef[0][p] = e[16+p];
                    c.priorDirectRef[1][p] = 1;
                    c.priorDirectMv[0][p] = {e[56+p*2], e[57+p*2]};
                    c.priorDirectMv[1][p] = {e[64+p*2], e[65+p*2]};
                }
            } else {
                for (int p = 0; p < 4; p++) {
                    c.priorDirectRef[0][p] = e[32+p];
                    c.priorDirectRef[1][p] = e[36+p];
                    c.priorDirectMv[0][p] = {e[40+p*2], e[41+p*2]};
                    c.priorDirectMv[1][p] = {e[48+p*2], e[49+p*2]};
                }
            }
        }
        for (int i = 3; i < NCASES; i += 11) { // differ only at BR block
            Case& c = cases[i];
            if (c.modeDirect == 0) continue;
            c.priorDirectMv[0][3].x ^= 1;
        }
        for (int i = 5; i < NCASES; i += 13) { // cache-equal except TR block
            Case& c = cases[i];
            if (c.modeDirect == 0) continue;
            std::array<int, OUTW> e = expected(c, cov0);
            if (c.modeDirect == 1) {
                for (int p = 0; p < 4; p++) {
                    c.priorDirectRef[0][p] = e[16+p]; c.priorDirectRef[1][p] = 1;
                    c.priorDirectMv[0][p] = {e[56+p*2], e[57+p*2]};
                    c.priorDirectMv[1][p] = {e[64+p*2], e[65+p*2]};
                }
            } else {
                for (int p = 0; p < 4; p++) {
                    c.priorDirectRef[0][p] = e[32+p]; c.priorDirectRef[1][p] = e[36+p];
                    c.priorDirectMv[0][p] = {e[40+p*2], e[41+p*2]};
                    c.priorDirectMv[1][p] = {e[48+p*2], e[49+p*2]};
                }
            }
            c.priorDirectMv[1][1].y ^= 1; // only checked when partition==D_8x8
        }
    }

    Coverage cov;
    std::vector<std::array<int, OUTW>> expv;
    expv.reserve(cases.size());
    for (auto& c : cases) expv.push_back(expected(c, cov));

    std::vector<uint32_t> inbuf(cases.size() * INW, 0), outbuf(cases.size() * OUTW, 0);
    for (size_t i = 0; i < cases.size(); i++) pack(cases[i], &inbuf[i * INW]);

    byteexact::Gpu gpu;
    std::vector<std::vector<uint32_t>> buffers{inbuf, outbuf};
    std::vector<uint32_t> push{(uint32_t)cases.size(), INW, OUTW};
    gpu.run(argv[1], buffers, push, (uint32_t)((cases.size() + 63) / 64));

    long mismatches = 0;
    for (size_t i = 0; i < cases.size(); i++) {
        for (int w = 0; w < OUTW; w++) {
            int got = (int)buffers[1][i * OUTW + w];
            if (got != expv[i][w]) {
                if (mismatches < 10)
                    std::cerr << "case " << i << " word " << w << ": got " << got
                              << " expected " << expv[i][w] << "\n";
                mismatches++;
            }
        }
        // input buffer must be untouched by the shader (readonly guard)
        for (int w = 0; w < INW; w++) {
            if (buffers[0][i * INW + w] != inbuf[i * INW + w]) mismatches++;
        }
    }
    std::cout << "mvpred-b: " << cases.size() << " cases x " << OUTW << " output words, "
              << "temporal(ok=" << cov.tempOk << " ret0map=" << cov.tempRet0Map
              << " ret0thread=" << cov.tempRet0Thread << " intraParts=" << cov.tempIntraPart << ") "
              << "spatial(bothNeg=" << cov.spatBothNeg << " zeroed=" << cov.spatZeroed
              << " earlyZero=" << cov.spatEarlyAllZero << " ret0thread=" << cov.spatRet0Thread << ") "
              << "dispatcher(none=" << cov.dispNone << " unchangedNoCopy=" << cov.dispUnchangedNoCopy
              << " changedP3=" << cov.dispChangedP3Only << " changedP12=" << cov.dispChangedP12 << ") "
              << "predA-mbaffTr=" << cov.predAMbaffTr
              << " dsfTd0=" << cov.dsfTdZero << " rbLowres=" << cov.rbLowres
              << " rbTempClip=" << cov.rbTempClip << "\n";

    bool coverageOk = cov.tempOk > 0 && cov.tempRet0Map > 0 && cov.tempRet0Thread > 0 &&
                      cov.spatZeroed > 0 && cov.spatBothNeg > 0 && cov.spatEarlyAllZero > 0 &&
                      cov.spatRet0Thread > 0 && cov.dispUnchangedNoCopy > 0 &&
                      cov.dispChangedP3Only > 0 && cov.dispChangedP12 > 0 && cov.dispNone > 0 &&
                      cov.dsfTdZero > 0 && cov.predAMbaffTr > 0 && cov.rbLowres > 0 &&
                      cov.rbTempClip > 0;
    if (!coverageOk) { std::cerr << "coverage failure: a required branch was never exercised\n"; return 1; }
    if (mismatches) { std::cerr << "FAIL: " << mismatches << " word mismatches\n"; return 1; }
    std::cout << "PASS mvpred_b (" << cases.size() << " cases, " << (long)cases.size() * OUTW
              << " output words compared)\n";
    return 0;
}
