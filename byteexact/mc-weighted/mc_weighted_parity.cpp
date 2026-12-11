// Parity driver for byteexact/mc-weighted/mc_weighted.comp.
//
// C reference functions below are copied VERBATIM from
// x264-vulkan/common/mc.c (scalar versions), with minimal stubs for
// pixel / BIT_DEPTH(=8) / PIXEL_MAX / x264_clip_pixel (common/common.h)
// and x264_weight_t (common/mc.h). x264_hpel_ref0/1 verbatim from
// common/tables.c. weightfn presence models scalar weight_cache()
// (mc.c: it only assigns w->weightfn = h->mc.weight).
//
// Usage: mc_weighted_parity <mc_weighted.spv>; exit 0 iff all cases match.

#include "../harness/parity_harness.hpp"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <random>
#include <string>
#include <vector>

// ---------------------------------------------------------------- stubs
typedef uint8_t pixel;
#define SIZEOF_PIXEL 1
#define BIT_DEPTH 8
#define PIXEL_MAX ((1 << BIT_DEPTH) - 1)
static inline pixel x264_clip_pixel(int x)
{
    return ( (x & ~PIXEL_MAX) ? (-x)>>31 & PIXEL_MAX : x );
}

struct x264_weight_t;
typedef void (*weight_fn_t)( pixel *, intptr_t, pixel *, intptr_t, const struct x264_weight_t *, int );
typedef struct x264_weight_t
{
    int16_t cachea[8];
    int16_t cacheb[8];
    int32_t i_denom;
    int32_t i_scale;
    int32_t i_offset;
    weight_fn_t *weightfn;
} x264_weight_t;

const uint8_t x264_hpel_ref0[16] = {0,1,1,1,0,1,1,1,2,3,3,3,0,1,1,1};
const uint8_t x264_hpel_ref1[16] = {0,0,1,0,2,2,3,2,2,2,3,2,2,2,3,2};

// ------------------------------------------- verbatim from common/mc.c
static inline void pixel_avg( pixel *dst,  intptr_t i_dst_stride,
                              pixel *src1, intptr_t i_src1_stride,
                              pixel *src2, intptr_t i_src2_stride, int i_width, int i_height )
{
    for( int y = 0; y < i_height; y++ )
    {
        for( int x = 0; x < i_width; x++ )
            dst[x] = ( src1[x] + src2[x] + 1 ) >> 1;
        dst  += i_dst_stride;
        src1 += i_src1_stride;
        src2 += i_src2_stride;
    }
}

static inline void pixel_avg_wxh( pixel *dst,  intptr_t i_dst,
                                  pixel *src1, intptr_t i_src1,
                                  pixel *src2, intptr_t i_src2, int width, int height )
{
    for( int y = 0; y < height; y++ )
    {
        for( int x = 0; x < width; x++ )
            dst[x] = ( src1[x] + src2[x] + 1 ) >> 1;
        src1 += i_src1;
        src2 += i_src2;
        dst += i_dst;
    }
}

/* Implicit weighted bipred only:
 * assumes log2_denom = 5, offset = 0, weight1 + weight2 = 64 */
static inline void pixel_avg_weight_wxh( pixel *dst,  intptr_t i_dst,
                                         pixel *src1, intptr_t i_src1,
                                         pixel *src2, intptr_t i_src2, int width, int height, int i_weight1 )
{
    int i_weight2 = 64 - i_weight1;
    for( int y = 0; y<height; y++, dst += i_dst, src1 += i_src1, src2 += i_src2 )
        for( int x = 0; x<width; x++ )
            dst[x] = x264_clip_pixel( (src1[x]*i_weight1 + src2[x]*i_weight2 + (1<<5)) >> 6 );
}

#define PIXEL_AVG_C( name, width, height ) \
static void name( pixel *pix1, intptr_t i_stride_pix1, \
                  pixel *pix2, intptr_t i_stride_pix2, \
                  pixel *pix3, intptr_t i_stride_pix3, int weight ) \
{ \
    if( weight == 32 ) \
        pixel_avg_wxh( pix1, i_stride_pix1, pix2, i_stride_pix2, pix3, i_stride_pix3, width, height ); \
    else \
        pixel_avg_weight_wxh( pix1, i_stride_pix1, pix2, i_stride_pix2, pix3, i_stride_pix3, width, height, weight ); \
}
PIXEL_AVG_C( pixel_avg_16x16, 16, 16 )
PIXEL_AVG_C( pixel_avg_16x8,  16, 8 )
PIXEL_AVG_C( pixel_avg_8x16,  8, 16 )
PIXEL_AVG_C( pixel_avg_8x8,   8, 8 )
PIXEL_AVG_C( pixel_avg_8x4,   8, 4 )
PIXEL_AVG_C( pixel_avg_4x16,  4, 16 )
PIXEL_AVG_C( pixel_avg_4x8,   4, 8 )
PIXEL_AVG_C( pixel_avg_4x4,   4, 4 )
PIXEL_AVG_C( pixel_avg_4x2,   4, 2 )
PIXEL_AVG_C( pixel_avg_2x8,   2, 8 )
PIXEL_AVG_C( pixel_avg_2x4,   2, 4 )
PIXEL_AVG_C( pixel_avg_2x2,   2, 2 )

#define opscale(x) dst[x] = x264_clip_pixel( ((src[x] * scale + (1<<(denom - 1))) >> denom) + offset )
#define opscale_noden(x) dst[x] = x264_clip_pixel( src[x] * scale + offset )
static void mc_weight( pixel *dst, intptr_t i_dst_stride, pixel *src, intptr_t i_src_stride,
                       const x264_weight_t *weight, int i_width, int i_height )
{
    int offset = weight->i_offset * (1 << (BIT_DEPTH-8));
    int scale = weight->i_scale;
    int denom = weight->i_denom;
    if( denom >= 1 )
    {
        for( int y = 0; y < i_height; y++, dst += i_dst_stride, src += i_src_stride )
            for( int x = 0; x < i_width; x++ )
                opscale( x );
    }
    else
    {
        for( int y = 0; y < i_height; y++, dst += i_dst_stride, src += i_src_stride )
            for( int x = 0; x < i_width; x++ )
                opscale_noden( x );
    }
}

#define MC_WEIGHT_C( name, width ) \
static void name( pixel *dst, intptr_t i_dst_stride, pixel *src, intptr_t i_src_stride, const x264_weight_t *weight, int height ) \
{ \
    mc_weight( dst, i_dst_stride, src, i_src_stride, weight, width, height );\
}

MC_WEIGHT_C( mc_weight_w20, 20 )
MC_WEIGHT_C( mc_weight_w16, 16 )
MC_WEIGHT_C( mc_weight_w12, 12 )
MC_WEIGHT_C( mc_weight_w8,   8 )
MC_WEIGHT_C( mc_weight_w4,   4 )
MC_WEIGHT_C( mc_weight_w2,   2 )

static weight_fn_t mc_weight_wtab[6] =
{
    mc_weight_w2,
    mc_weight_w4,
    mc_weight_w8,
    mc_weight_w12,
    mc_weight_w16,
    mc_weight_w20,
};

static void mc_copy( pixel *src, intptr_t i_src_stride, pixel *dst, intptr_t i_dst_stride, int i_width, int i_height )
{
    for( int y = 0; y < i_height; y++ )
    {
        memcpy( dst, src, i_width * SIZEOF_PIXEL );
        src += i_src_stride;
        dst += i_dst_stride;
    }
}

static void mc_luma( pixel *dst,    intptr_t i_dst_stride,
                     pixel *src[4], intptr_t i_src_stride,
                     int mvx, int mvy,
                     int i_width, int i_height, const x264_weight_t *weight )
{
    int qpel_idx = ((mvy&3)<<2) + (mvx&3);
    int offset = (mvy>>2)*i_src_stride + (mvx>>2);
    pixel *src1 = src[x264_hpel_ref0[qpel_idx]] + offset + ((mvy&3) == 3) * i_src_stride;

    if( qpel_idx & 5 ) /* qpel interpolation needed */
    {
        pixel *src2 = src[x264_hpel_ref1[qpel_idx]] + offset + ((mvx&3) == 3);
        pixel_avg( dst, i_dst_stride, src1, i_src_stride,
                   src2, i_src_stride, i_width, i_height );
        if( weight->weightfn )
            mc_weight( dst, i_dst_stride, dst, i_dst_stride, weight, i_width, i_height );
    }
    else if( weight->weightfn )
        mc_weight( dst, i_dst_stride, src1, i_src_stride, weight, i_width, i_height );
    else
        mc_copy( src1, i_src_stride, dst, i_dst_stride, i_width, i_height );
}

static pixel *get_ref( pixel *dst,   intptr_t *i_dst_stride,
                       pixel *src[4], intptr_t i_src_stride,
                       int mvx, int mvy,
                       int i_width, int i_height, const x264_weight_t *weight )
{
    int qpel_idx = ((mvy&3)<<2) + (mvx&3);
    int offset = (mvy>>2)*i_src_stride + (mvx>>2);
    pixel *src1 = src[x264_hpel_ref0[qpel_idx]] + offset + ((mvy&3) == 3) * i_src_stride;

    if( qpel_idx & 5 ) /* qpel interpolation needed */
    {
        pixel *src2 = src[x264_hpel_ref1[qpel_idx]] + offset + ((mvx&3) == 3);
        pixel_avg( dst, *i_dst_stride, src1, i_src_stride,
                   src2, i_src_stride, i_width, i_height );
        if( weight->weightfn )
            mc_weight( dst, *i_dst_stride, dst, *i_dst_stride, weight, i_width, i_height );
        return dst;
    }
    else if( weight->weightfn )
    {
        mc_weight( dst, *i_dst_stride, src1, i_src_stride, weight, i_width, i_height );
        return dst;
    }
    else
    {
        *i_dst_stride = i_src_stride;
        return src1;
    }
}

/* full chroma mc (ie until 1/8 pixel)*/
static void mc_chroma( pixel *dstu, pixel *dstv, intptr_t i_dst_stride,
                       pixel *src, intptr_t i_src_stride,
                       int mvx, int mvy,
                       int i_width, int i_height )
{
    pixel *srcp;

    int d8x = mvx&0x07;
    int d8y = mvy&0x07;
    int cA = (8-d8x)*(8-d8y);
    int cB = d8x    *(8-d8y);
    int cC = (8-d8x)*d8y;
    int cD = d8x    *d8y;

    src += (mvy >> 3) * i_src_stride + (mvx >> 3)*2;
    srcp = &src[i_src_stride];

    for( int y = 0; y < i_height; y++ )
    {
        for( int x = 0; x < i_width; x++ )
        {
            dstu[x] = ( cA*src[2*x]  + cB*src[2*x+2] +
                        cC*srcp[2*x] + cD*srcp[2*x+2] + 32 ) >> 6;
            dstv[x] = ( cA*src[2*x+1]  + cB*src[2*x+3] +
                        cC*srcp[2*x+1] + cD*srcp[2*x+3] + 32 ) >> 6;
        }
        dstu += i_dst_stride;
        dstv += i_dst_stride;
        src   = srcp;
        srcp += i_src_stride;
    }
}

// ---------------------------------------------------------------- driver
static byteexact::Gpu* g_gpu = nullptr;
static const char* g_spv = nullptr;
static long g_cases = 0, g_failedCases = 0, g_mismatchWords = 0, g_words = 0;
static long g_printed = 0;

enum Pattern { RND, ZERO, MAXP, CHECK };
static void fillPattern(std::vector<uint8_t>& v, int stride, Pattern p, uint32_t seed) {
    std::mt19937 rng(seed);
    for (size_t i = 0; i < v.size(); ++i) {
        int x = stride ? int(i % (size_t)stride) : 0, y = stride ? int(i / (size_t)stride) : 0;
        switch (p) {
            case RND: v[i] = uint8_t(rng() & 0xff); break;
            case ZERO: v[i] = 0; break;
            case MAXP: v[i] = 255; break;
            case CHECK: v[i] = ((x + y) & 1) ? 255 : 0; break;
        }
    }
}
static std::vector<uint32_t> toWords(const std::vector<uint8_t>& v) {
    std::vector<uint32_t> w(v.size());
    for (size_t i = 0; i < v.size(); ++i) w[i] = v[i];
    return w;
}
static std::vector<uint32_t> push16(int mode, int w, int h, int ds, int ss, int ss2,
                                    int mvx, int mvy, int weighted, int scale, int denom,
                                    int offset, int scaleV = 0, int denomV = 0,
                                    int offsetV = 0, int weightedV = 0) {
    int vals[16] = {mode, w, h, ds, ss, ss2, mvx, mvy, weighted,
                    scale, denom, offset, scaleV, denomV, offsetV, weightedV};
    std::vector<uint32_t> p(16);
    for (int i = 0; i < 16; ++i) p[i] = uint32_t(int32_t(vals[i]));
    return p;
}
static void compareCase(const std::string& label, const std::vector<uint32_t>& got,
                        const std::vector<uint32_t>& exp) {
    ++g_cases; g_words += (long)exp.size();
    long bad = 0; size_t first = 0;
    for (size_t i = 0; i < exp.size(); ++i)
        if (got[i] != exp[i]) { if (!bad) first = i; ++bad; }
    if (bad) {
        ++g_failedCases; g_mismatchWords += bad;
        if (g_printed < 20) {
            ++g_printed;
            std::fprintf(stderr, "FAIL %s: %ld/%zu words mismatch, first @%zu got=%u exp=%u\n",
                         label.c_str(), bad, exp.size(), first, got[first], exp[first]);
        }
    }
}
static x264_weight_t makeWeight(bool weighted, int scale, int denom, int offset) {
    x264_weight_t w{}; w.i_scale = scale; w.i_denom = denom; w.i_offset = offset;
    w.weightfn = weighted ? mc_weight_wtab : nullptr; // scalar weight_cache()
    return w;
}
static const uint8_t SENTINEL = 0xA5;
static uint32_t seedFor(const char* tag) {
    static uint32_t ctr = 0;
    uint32_t h = 2166136261u;
    for (const char* p = tag; *p; ++p) h = (h ^ uint8_t(*p)) * 16777619u;
    return h + 0x9e3779b9u * (++ctr);
}

// ---- mc_weight direct + mc_weight_wtab widths (shader mode 0)
static void testMcWeightOne(int w, int h, int denom, int scale, int offset,
                            Pattern pat, const char* tag) {
    int sw = w + 3, dw = w + 5;
    std::vector<uint8_t> srcC(sw * (h + 2)), dstC(dw * (h + 2), SENTINEL);
    fillPattern(srcC, sw, pat, seedFor(tag));
    x264_weight_t wt = makeWeight(true, scale, denom, offset);
    mc_weight(dstC.data(), dw, srcC.data(), sw, &wt, w, h);
    auto dstW = toWords(dstC); // will be overwritten by GPU; rebuild input below
    std::vector<uint8_t> dstIn(dw * (h + 2), SENTINEL);
    auto buffers = std::vector<std::vector<uint32_t>>{toWords(dstIn), toWords(srcC)};
    g_gpu->run(g_spv, buffers, push16(0, w, h, dw, sw, 0, 0, 0, 1, scale, denom, offset),
               uint32_t((w * h + 63) / 64));
    char buf[256];
    std::snprintf(buf, sizeof buf, "mc_weight %s w=%d h=%d denom=%d scale=%d off=%d pat=%d",
                  tag, w, h, denom, scale, offset, int(pat));
    compareCase(buf, buffers[0], dstW);
}
static void testMcWeight() {
    const int scales[] = {0, 1, 64, 127, 128, 192, 255};
    const int offsets[] = {-128, -1, 0, 1, 128};
    for (int denom = 0; denom <= 7; ++denom)
        for (int s : scales) for (int o : offsets)
            testMcWeightOne(16, 16, denom, s, o, RND, "core");
    for (Pattern p : {ZERO, MAXP, CHECK})
        for (int denom : {0, 7}) for (int s : {0, 128, 255}) for (int o : {-128, 0, 127})
            testMcWeightOne(16, 16, denom, s, o, p, "edge");
    // wtab widths 2/4/8/12/16/20 through verbatim table entries
    const int widths[] = {2, 4, 8, 12, 16, 20};
    const int heights[] = {1, 3, 8, 16};
    int hi = 0;
    for (int wi = 0; wi < 6; ++wi) {
        int w = widths[wi];
        for (int denom : {0, 1, 5, 7}) for (int s : {1, 64, 192, 255})
            for (int o : {-128, 0, 1}) {
                int h = heights[(hi++) % 4];
                int sw = w + 3, dw = w + 5;
                std::vector<uint8_t> srcC(sw * (h + 2)), dstC(dw * (h + 2), SENTINEL);
                fillPattern(srcC, sw, RND, seedFor("wtab"));
                x264_weight_t wt = makeWeight(true, s, denom, o);
                mc_weight_wtab[wi](dstC.data(), dw, srcC.data(), sw, &wt, h);
                std::vector<uint8_t> dstIn(dw * (h + 2), SENTINEL);
                auto buffers = std::vector<std::vector<uint32_t>>{toWords(dstIn), toWords(srcC)};
                g_gpu->run(g_spv, buffers, push16(0, w, h, dw, sw, 0, 0, 0, 1, s, denom, o),
                           uint32_t((w * h + 63) / 64));
                char buf[256];
                std::snprintf(buf, sizeof buf, "mc_weight_wtab[%d] w=%d h=%d denom=%d scale=%d off=%d",
                              wi, w, h, denom, s, o);
                compareCase(buf, buffers[0], toWords(dstC));
            }
    }
}

// ---- mc_luma (mode 1) and get_ref (mode 2)
struct WCombo { bool weighted; int scale, denom, offset; };
static void testLumaOne(bool getRef, int mvx, int mvy, int w, int h,
                        const WCombo& c, Pattern pat) {
    const int SS = 64, PLANE = SS * 64, PAD = 16 * SS + 16;
    std::vector<uint8_t> planes[4];
    pixel* srcp[4];
    std::vector<uint32_t> gpuSrc;
    for (int p = 0; p < 4; ++p) {
        planes[p].assign(PLANE, 0);
        fillPattern(planes[p], SS, pat, seedFor("luma") + uint32_t(p * 7919));
        srcp[p] = planes[p].data() + PAD;
        auto words = toWords(planes[p]);
        gpuSrc.insert(gpuSrc.end(), words.begin(), words.end());
    }
    int dw = w + 5;
    std::vector<uint8_t> dstC(dw * (h + 2), SENTINEL);
    x264_weight_t wt = makeWeight(c.weighted, c.scale, c.denom, c.offset);
    int expPlane = -2, expOff = 0, expStride = 0;
    if (getRef) {
        intptr_t dstr = dw;
        pixel* r = get_ref(dstC.data(), &dstr, srcp, SS, mvx, mvy, w, h, &wt);
        if (r == dstC.data()) { expPlane = -1; expOff = 0; expStride = dw; }
        else {
            for (int p = 0; p < 4; ++p)
                if (r >= planes[p].data() && r < planes[p].data() + PLANE) {
                    // shader contract: absolute index within the plane buffer
                    expPlane = p; expOff = int(r - planes[p].data()); }
            expStride = int(dstr);
        }
    } else {
        mc_luma(dstC.data(), dw, srcp, SS, mvx, mvy, w, h, &wt);
    }
    std::vector<uint8_t> dstIn(dw * (h + 2), SENTINEL);
    // bindings: 0=dst, 1=src planes, 2=dummy, 3=get_ref info (mode 2)
    std::vector<std::vector<uint32_t>> buffers{toWords(dstIn), gpuSrc,
        std::vector<uint32_t>{0u},
        std::vector<uint32_t>{0xdeadbeefu, 0xdeadbeefu, 0xdeadbeefu}};
    auto push = push16(getRef ? 2 : 1, w, h, dw, SS, 0, mvx, mvy,
                       c.weighted ? 1 : 0, c.scale, c.denom, c.offset);
    g_gpu->run(g_spv, buffers, push, uint32_t((w * h + 63) / 64));
    char buf[320];
    std::snprintf(buf, sizeof buf, "%s mv=(%d,%d) w=%d h=%d weighted=%d scale=%d denom=%d off=%d pat=%d",
                  getRef ? "get_ref" : "mc_luma", mvx, mvy, w, h, int(c.weighted),
                  c.scale, c.denom, c.offset, int(pat));
    compareCase(buf, buffers[0], toWords(dstC));
    if (getRef) {
        ++g_cases; g_words += 3;
        int32_t gp = int32_t(buffers[3][0]), go = int32_t(buffers[3][1]), gs = int32_t(buffers[3][2]);
        if (gp != expPlane || go != expOff || gs != expStride) {
            ++g_failedCases; g_mismatchWords += 3;
            if (g_printed < 20) { ++g_printed;
                std::fprintf(stderr, "FAIL %s refinfo: got (plane=%d off=%d stride=%d) exp (%d,%d,%d)\n",
                             buf, gp, go, gs, expPlane, expOff, expStride); }
        }
    }
}
static void testLuma() {
    const WCombo combos[] = {
        {true, 1, 0, 0}, {true, 255, 0, -128}, {true, 64, 5, 0}, {true, 33, 5, 1},
        {true, 128, 7, -1}, {true, 0, 7, 127}, {true, 192, 3, 128}, {true, 127, 1, -128},
        {false, 64, 5, 0},
    };
    const int sizes[][2] = {{16,16},{4,8},{8,4}};
    for (int fy = 0; fy < 4; ++fy) for (int fx = 0; fx < 4; ++fx)
        for (auto& sz : sizes) for (auto& c : combos) {
            int phase = fy * 4 + fx;
            int bx = (phase % 5 == 4) ? -6 : 8;   // some negative-MV cases
            int by = (phase % 7 == 6) ? -3 : 8;
            testLumaOne(false, bx + fx, by + fy, sz[0], sz[1], c, RND);
        }
    const int sizes2[][2] = {{16,16},{16,8},{8,16},{8,8},{4,4},{4,8}};
    const WCombo sub[] = {{true,64,5,0},{true,1,0,0},{false,64,5,0}};
    for (auto& sz : sizes2) for (int ph : {0, 5, 10, 15}) for (auto& c : sub)
        testLumaOne(false, 8 + (ph & 3), 8 + (ph >> 2), sz[0], sz[1], c, RND);
    for (Pattern p : {ZERO, MAXP}) for (int ph : {0, 1, 5, 15}) for (auto& c : sub)
        testLumaOne(false, 8 + (ph & 3), 8 + (ph >> 2), 16, 16, c, p);
    // get_ref: weighted / unweighted / copy-return selection, refInfo compared
    const WCombo gcombos[] = {{true,64,5,0},{true,255,0,127},{true,128,7,-128},{false,64,5,0}};
    for (int fy = 0; fy < 4; ++fy) for (int fx = 0; fx < 4; ++fx)
        for (auto& c : gcombos) for (int szi = 0; szi < 2; ++szi) {
            int w = szi ? 8 : 16, h = szi ? 8 : 16;
            int bx = ((fy*4+fx) % 5 == 4) ? -6 : 8, by = ((fy*4+fx) % 7 == 6) ? -3 : 8;
            testLumaOne(true, bx + fx, by + fy, w, h, c, RND);
        }
}

// ---- pixel_avg_* (mode 3)
static void testAvg() {
    struct Sz { int w, h; void (*fn)(pixel*,intptr_t,pixel*,intptr_t,pixel*,intptr_t,int); };
    const Sz sizes[] = {
        {16,16,pixel_avg_16x16},{16,8,pixel_avg_16x8},{8,16,pixel_avg_8x16},{8,8,pixel_avg_8x8},
        {8,4,pixel_avg_8x4},{4,16,pixel_avg_4x16},{4,8,pixel_avg_4x8},{4,4,pixel_avg_4x4},
        {4,2,pixel_avg_4x2},{2,8,pixel_avg_2x8},{2,4,pixel_avg_2x4},{2,2,pixel_avg_2x2},
    };
    auto one = [&](const Sz& s, int weight, Pattern pat) {
        int w = s.w, h = s.h, s1 = w + 3, s2 = w + 7, dw = w + 5;
        std::vector<uint8_t> a(s1*(h+2)), b(s2*(h+2)), dstC(dw*(h+2), SENTINEL);
        fillPattern(a, s1, pat, seedFor("avg1"));
        fillPattern(b, s2, pat, seedFor("avg2"));
        s.fn(dstC.data(), dw, a.data(), s1, b.data(), s2, weight);
        std::vector<uint8_t> dstIn(dw*(h+2), SENTINEL);
        auto buffers = std::vector<std::vector<uint32_t>>{toWords(dstIn), toWords(a), toWords(b)};
        g_gpu->run(g_spv, buffers, push16(3, w, h, dw, s1, s2, 0, 0, 0, weight, 0, 0),
                   uint32_t((w*h + 63)/64));
        char buf[256];
        std::snprintf(buf, sizeof buf, "pixel_avg_%dx%d weight=%d pat=%d", w, h, weight, int(pat));
        compareCase(buf, buffers[0], toWords(dstC));
    };
    for (auto& s : sizes) for (int wt : {0, 1, 32, 33, 64}) one(s, wt, RND);
    for (int i : {0, 7, 11}) for (int wt : {127, 192, 255}) one(sizes[i], wt, RND);
    for (auto& s : sizes) for (int wt : {32, 64}) one(s, wt, MAXP);
}

// ---- mc_chroma + weighted planes (mode 4)
static void testChroma() {
    const int SS = 64, PAD = 16*SS + 16;
    struct CCombo { bool wu, wv; int su, du, ou, sv, dv, ov; };
    const CCombo combos[] = {
        {false,false, 64,5,0,     64,5,0},
        {true, false, 64,5,0,     64,5,0},
        {false,true,  64,5,0,     64,5,0},
        {true, true,  64,5,0,     64,5,0},
        {true, true,  255,0,-128, 255,0,-128},
        {true, true,  0,7,127,    0,7,127},
        {true, true,  192,3,128,  1,1,-1},
        {true, true,  128,7,-128, 127,1,127},
    };
    const int mvs[][2] = {{16,16},{19,21},{23,23},{17,18},{13,11},{-3,10},{8,-6}};
    const int sizes[][2] = {{8,8},{8,4},{4,4},{2,2},{6,8}};
    for (auto& mv : mvs) for (auto& sz : sizes) for (auto& c : combos) {
        int w = sz[0], h = sz[1], dw = w + 4;
        std::vector<uint8_t> srcC(SS*64);
        fillPattern(srcC, SS, RND, seedFor("chroma"));
        std::vector<uint8_t> du(dw*(h+2), SENTINEL), dv(dw*(h+2), SENTINEL);
        pixel* base = srcC.data() + PAD;
        mc_chroma(du.data(), dv.data(), dw, base, SS, mv[0], mv[1], w, h);
        x264_weight_t wu = makeWeight(c.wu, c.su, c.du, c.ou);
        x264_weight_t wv = makeWeight(c.wv, c.sv, c.dv, c.ov);
        if (wu.weightfn) mc_weight(du.data(), dw, du.data(), dw, &wu, w, h);
        if (wv.weightfn) mc_weight(dv.data(), dw, dv.data(), dw, &wv, w, h);
        std::vector<uint8_t> duIn(dw*(h+2), SENTINEL), dvIn(dw*(h+2), SENTINEL);
        auto buffers = std::vector<std::vector<uint32_t>>{toWords(duIn), toWords(srcC), toWords(dvIn)};
        auto push = push16(4, w, h, dw, SS, 0, mv[0], mv[1],
                           c.wu?1:0, c.su, c.du, c.ou, c.sv, c.dv, c.ov, c.wv?1:0);
        g_gpu->run(g_spv, buffers, push, uint32_t((w*h + 63)/64));
        char buf[340];
        std::snprintf(buf, sizeof buf, "mc_chroma+wt mv=(%d,%d) w=%d h=%d wu=%d(s%d,d%d,o%d) wv=%d(s%d,d%d,o%d)",
                      mv[0], mv[1], w, h, int(c.wu), c.su, c.du, c.ou, int(c.wv), c.sv, c.dv, c.ov);
        compareCase(buf, buffers[0], toWords(du));
        compareCase(std::string(buf) + " [V]", buffers[2], toWords(dv));
    }
    // all-0 / all-255 extremes on a representative subset
    for (Pattern p : {ZERO, MAXP}) for (int ci : {0, 4, 6}) {
        auto& c = combos[ci];
        int w = 8, h = 8, dw = w + 4;
        std::vector<uint8_t> srcC(SS*64);
        fillPattern(srcC, SS, p, seedFor("chromaX"));
        std::vector<uint8_t> du(dw*(h+2), SENTINEL), dv(dw*(h+2), SENTINEL);
        mc_chroma(du.data(), dv.data(), dw, srcC.data() + PAD, SS, 19, 21, w, h);
        x264_weight_t wu = makeWeight(c.wu, c.su, c.du, c.ou);
        x264_weight_t wv = makeWeight(c.wv, c.sv, c.dv, c.ov);
        if (wu.weightfn) mc_weight(du.data(), dw, du.data(), dw, &wu, w, h);
        if (wv.weightfn) mc_weight(dv.data(), dw, dv.data(), dw, &wv, w, h);
        std::vector<uint8_t> duIn(dw*(h+2), SENTINEL), dvIn(dw*(h+2), SENTINEL);
        auto buffers = std::vector<std::vector<uint32_t>>{toWords(duIn), toWords(srcC), toWords(dvIn)};
        auto push = push16(4, w, h, dw, SS, 0, 19, 21, c.wu?1:0, c.su, c.du, c.ou, c.sv, c.dv, c.ov, c.wv?1:0);
        g_gpu->run(g_spv, buffers, push, uint32_t((w*h + 63)/64));
        char buf[200];
        std::snprintf(buf, sizeof buf, "mc_chroma+wt-extreme combo=%d pat=%d", ci, int(p));
        compareCase(buf, buffers[0], toWords(du));
        compareCase(std::string(buf) + " [V]", buffers[2], toWords(dv));
    }
}

int main(int argc, char** argv) {
    if (argc != 2) { std::fprintf(stderr, "usage: mc_weighted_parity <mc_weighted.spv>\n"); return 2; }
    g_spv = argv[1];
    try {
        byteexact::Gpu gpu;
        g_gpu = &gpu;
        testMcWeight();
        testLuma();
        testAvg();
        testChroma();
    } catch (const std::exception& e) {
        std::fprintf(stderr, "mc_weighted_parity: exception: %s\n", e.what());
        return 2;
    }
    std::printf("mc_weighted_parity: cases=%ld failed_cases=%ld words_compared=%ld mismatch_words=%ld %s\n",
                g_cases, g_failedCases, g_words, g_mismatchWords,
                g_failedCases ? "FAIL" : "PASS");
    return g_failedCases ? 1 : 0;
}
