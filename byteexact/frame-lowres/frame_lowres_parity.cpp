// frame_lowres_parity.cpp -- U11 (frame-lowres) parity driver.
// Usage: frame_lowres_parity <frame_lowres.spv>
//
// C reference functions below are copied verbatim from x264-vulkan
// common/pixel.c (sad_8x8, satd_8x4/8x8, predict_8x8c_{dc,h,v}_c,
// intra_mbcmp_x3_8x8c) with minimal type stubs, plus a wrapper that
// reproduces, line for line, the arithmetic of slicetype_mb_cost /
// slicetype_frame_cost (encoder/slicetype.c) for the supplied-MV
// (do_search == 0) evaluation path. See README.md for what is and is
// not covered relative to the full slicetype_mb_cost.

#include "../harness/parity_harness.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <random>
#include <vector>

using std::int32_t;
using std::uint32_t;
using std::uint64_t;

// ---------------------------------------------------------------- stubs
typedef int pixel;             // samples held unpacked for the reference
#define FDEC_STRIDE 32
#define FENC_STRIDE 32

#if 0 // BIT_DEPTH == 8: common/pixel.c:233-239
typedef uint16_t sum_t;
typedef uint32_t sum2_t;
#else
typedef uint32_t sum_t;        // BIT_DEPTH > 8 variant (second copy below)
typedef uint64_t sum2_t;
#endif
#define BITS_PER_SUM (8 * sizeof(sum_t))

#define HADAMARD4(d0, d1, d2, d3, s0, s1, s2, s3) {\
    sum2_t t0 = s0 + s1;\
    sum2_t t1 = s0 - s1;\
    sum2_t t2 = s2 + s3;\
    sum2_t t3 = s2 - s3;\
    d0 = t0 + t2;\
    d2 = t0 - t2;\
    d1 = t1 + t3;\
    d3 = t1 - t3;\
}

// in: a pseudo-simd number of the form x+(y<<16)
// return: abs(x)+(abs(y)<<16)
static inline sum2_t abs2( sum2_t a )
{
    sum2_t s = ((a>>(BITS_PER_SUM-1))&(((sum2_t)1<<BITS_PER_SUM)+1))*((sum_t)-1);
    return (a+s)^s;
}

// ---- verbatim: common/pixel.c x264_pixel_sad_8x8 (PIXEL_SAD_C, lines 55-80)
static int x264_pixel_sad_8x8( pixel *pix1, intptr_t i_stride_pix1,
                               pixel *pix2, intptr_t i_stride_pix2 )
{
    int i_sum = 0;
    for( int y = 0; y < 8; y++ )
    {
        for( int x = 0; x < 8; x++ )
        {
            i_sum += abs( pix1[x] - pix2[x] );
        }
        pix1 += i_stride_pix1;
        pix2 += i_stride_pix2;
    }
    return i_sum;
}

// ---- verbatim body: common/pixel.c x264_pixel_satd_8x4 (lines 290-309),
// ---- instantiated for both BIT_DEPTH typedef sets via macro rename.
#define DEFINE_SATD_8X8(SUFFIX) \
static int x264_pixel_satd_8x4##SUFFIX( pixel *pix1, intptr_t i_pix1, pixel *pix2, intptr_t i_pix2 ) \
{ \
    sum2_t tmp[4][4]; \
    sum2_t a0, a1, a2, a3; \
    sum2_t sum = 0; \
    for( int i = 0; i < 4; i++, pix1 += i_pix1, pix2 += i_pix2 ) \
    { \
        a0 = (sum2_t)(pix1[0] - pix2[0]) + ((sum2_t)(pix1[4] - pix2[4]) << BITS_PER_SUM); \
        a1 = (sum2_t)(pix1[1] - pix2[1]) + ((sum2_t)(pix1[5] - pix2[5]) << BITS_PER_SUM); \
        a2 = (sum2_t)(pix1[2] - pix2[2]) + ((sum2_t)(pix1[6] - pix2[6]) << BITS_PER_SUM); \
        a3 = (sum2_t)(pix1[3] - pix2[3]) + ((sum2_t)(pix1[7] - pix2[7]) << BITS_PER_SUM); \
        HADAMARD4( tmp[i][0], tmp[i][1], tmp[i][2], tmp[i][3], a0,a1,a2,a3 ); \
    } \
    for( int i = 0; i < 4; i++ ) \
    { \
        HADAMARD4( a0, a1, a2, a3, tmp[0][i], tmp[1][i], tmp[2][i], tmp[3][i] ); \
        sum += abs2(a0) + abs2(a1) + abs2(a2) + abs2(a3); \
    } \
    return (((sum_t)sum) + (sum>>BITS_PER_SUM)) >> 1; \
} \
static int x264_pixel_satd_8x8##SUFFIX( pixel *pix1, intptr_t i_pix1, pixel *pix2, intptr_t i_pix2 ) \
{ \
    int sum = x264_pixel_satd_8x4##SUFFIX( pix1, i_pix1, pix2, i_pix2 ) \
            + x264_pixel_satd_8x4##SUFFIX( pix1+4*i_pix1, i_pix1, pix2+4*i_pix2, i_pix2 ); \
    return sum; \
}
DEFINE_SATD_8X8(_bd10) // BIT_DEPTH>8 typedefs above (uint32_t/uint64_t)

// 8-bit instantiation: re-typedef by shadowing is impossible in one TU, so
// the bd8 copy is written with explicit uint16_t/uint32_t types; the body
// is character-identical to the macro above apart from the type names.
#define HADAMARD4_8(d0, d1, d2, d3, s0, s1, s2, s3) {\
    uint32_t t0 = s0 + s1; uint32_t t1 = s0 - s1; uint32_t t2 = s2 + s3; uint32_t t3 = s2 - s3;\
    d0 = t0 + t2; d2 = t0 - t2; d1 = t1 + t3; d3 = t1 - t3; }
static inline uint32_t abs2_8( uint32_t a )
{
    uint32_t s = ((a>>15)&(((uint32_t)1<<16)+1))*((uint16_t)-1);
    return (a+s)^s;
}
static int x264_pixel_satd_8x4_bd8( pixel *pix1, intptr_t i_pix1, pixel *pix2, intptr_t i_pix2 )
{
    uint32_t tmp[4][4];
    uint32_t a0, a1, a2, a3;
    uint32_t sum = 0;
    for( int i = 0; i < 4; i++, pix1 += i_pix1, pix2 += i_pix2 )
    {
        a0 = (uint32_t)(pix1[0] - pix2[0]) + ((uint32_t)(pix1[4] - pix2[4]) << 16);
        a1 = (uint32_t)(pix1[1] - pix2[1]) + ((uint32_t)(pix1[5] - pix2[5]) << 16);
        a2 = (uint32_t)(pix1[2] - pix2[2]) + ((uint32_t)(pix1[6] - pix2[6]) << 16);
        a3 = (uint32_t)(pix1[3] - pix2[3]) + ((uint32_t)(pix1[7] - pix2[7]) << 16);
        HADAMARD4_8( tmp[i][0], tmp[i][1], tmp[i][2], tmp[i][3], a0,a1,a2,a3 );
    }
    for( int i = 0; i < 4; i++ )
    {
        HADAMARD4_8( a0, a1, a2, a3, tmp[0][i], tmp[1][i], tmp[2][i], tmp[3][i] );
        sum += abs2_8(a0) + abs2_8(a1) + abs2_8(a2) + abs2_8(a3);
    }
    return (((uint16_t)sum) + (sum>>16)) >> 1;
}
static int x264_pixel_satd_8x8_bd8( pixel *pix1, intptr_t i_pix1, pixel *pix2, intptr_t i_pix2 )
{
    int sum = x264_pixel_satd_8x4_bd8( pix1, i_pix1, pix2, i_pix2 )
            + x264_pixel_satd_8x4_bd8( pix1+4*i_pix1, i_pix1, pix2+4*i_pix2, i_pix2 );
    return sum;
}

// ---- verbatim bodies: common/predict.c predict_8x8c_{dc,h,v}_c
// ---- (lines 221-281), MPIXEL_X4 splats replaced by plain stores.
void x264_predict_8x8c_dc_c( pixel *src )
{
    int s0 = 0, s1 = 0, s2 = 0, s3 = 0;
    for( int i = 0; i < 4; i++ )
    {
        s0 += src[i - FDEC_STRIDE];
        s1 += src[i + 4 - FDEC_STRIDE];
        s2 += src[-1 + i * FDEC_STRIDE];
        s3 += src[-1 + (i+4)*FDEC_STRIDE];
    }
    pixel dc0 = ( s0 + s2 + 4 ) >> 3;
    pixel dc1 = ( s1 + 2 ) >> 2;
    pixel dc2 = ( s3 + 2 ) >> 2;
    pixel dc3 = ( s1 + s3 + 4 ) >> 3;
    for( int y = 0; y < 4; y++ )
    {
        for( int x = 0; x < 4; x++ ) src[x] = dc0;
        for( int x = 0; x < 4; x++ ) src[x+4] = dc1;
        src += FDEC_STRIDE;
    }
    for( int y = 0; y < 4; y++ )
    {
        for( int x = 0; x < 4; x++ ) src[x] = dc2;
        for( int x = 0; x < 4; x++ ) src[x+4] = dc3;
        src += FDEC_STRIDE;
    }
}
void x264_predict_8x8c_h_c( pixel *src )
{
    for( int i = 0; i < 8; i++ )
    {
        pixel v = src[-1];
        for( int x = 0; x < 8; x++ ) src[x] = v;
        src += FDEC_STRIDE;
    }
}
void x264_predict_8x8c_v_c( pixel *src )
{
    pixel v0[8], v1[8];
    for( int x = 0; x < 4; x++ ) v0[x] = src[x-FDEC_STRIDE];
    for( int x = 0; x < 4; x++ ) v1[x] = src[x+4-FDEC_STRIDE];
    for( int i = 0; i < 8; i++ )
    {
        for( int x = 0; x < 4; x++ ) src[x] = v0[x];
        for( int x = 0; x < 4; x++ ) src[x+4] = v1[x];
        src += FDEC_STRIDE;
    }
}

// ---- verbatim body: common/pixel.c INTRA_MBCMP x3 for satd/sad 8x8c
// ---- (lines 542-556): res[0]=dc, res[1]=h, res[2]=v for size 8x8.
static void intra_mbcmp_x3_8x8c( pixel *fenc, pixel *fdec, int res[3], int use_satd, int bd_shift )
{
    auto cmp = [&]( pixel *a, intptr_t sa, pixel *b, intptr_t sb ) {
        if( !use_satd ) return x264_pixel_sad_8x8( a, sa, b, sb );
        return bd_shift ? x264_pixel_satd_8x8_bd10( a, sa, b, sb )
                        : x264_pixel_satd_8x8_bd8( a, sa, b, sb );
    };
    x264_predict_8x8c_dc_c( fdec );
    res[0] = cmp( fdec, FDEC_STRIDE, fenc, FENC_STRIDE );
    x264_predict_8x8c_h_c( fdec );
    res[1] = cmp( fdec, FDEC_STRIDE, fenc, FENC_STRIDE );
    x264_predict_8x8c_v_c( fdec );
    res[2] = cmp( fdec, FDEC_STRIDE, fenc, FENC_STRIDE );
}

// ---- verbatim body: common/mc.c pixel_avg_weight_wxh / pixel_avg_wxh
static int clip_pixel_( int v, int bd_shift )
{
    int mx = (1 << (8 + bd_shift)) - 1;
    return v < 0 ? 0 : (v > mx ? mx : v);
}

// ================================================================ wrapper
#define COST_MAX (1<<28)
#define LOWRES_COST_MASK ((1<<14)-1)
#define LOWRES_COST_SHIFT 14
#define COPY2_IF_LT(x,y,a,b) do{ if( (y) < (x) ){ (x) = (y); (a) = (b); } }while(0)

struct Params {
    int mb_w, mb_h, stride, width, height;
    int lambda, use_satd, bd_shift;
    int bidir, weighted_bipred, dist_scale;
    int aq_mode, intra_calculated, intra_frame, is_p1, bframe_bias;
};

struct Plane { std::vector<pixel> px; }; // stride x height used region

static pixel sample_clamp( const Plane& p, const Params& P, int x, int y )
{
    x = std::max(0, std::min(x, P.width - 1));
    y = std::max(0, std::min(y, P.height - 1));
    return p.px[y * P.stride + x];
}

static int mbcmp_ref( const Params& P, pixel* a, int sa, pixel* b, int sb )
{
    if( !P.use_satd ) return x264_pixel_sad_8x8( a, sa, b, sb );
    return P.bd_shift ? x264_pixel_satd_8x8_bd10( a, sa, b, sb )
                      : x264_pixel_satd_8x8_bd8( a, sa, b, sb );
}

// Reference implementation of the shader contract. Lines mirror
// slicetype_mb_cost (encoder/slicetype.c:514-791) with do_search==0
// supplied MVs, and the accumulation in slicetype_frame_cost (936-989).
static void ref_run( const Params& P, const Plane& fenc, const Plane& ref0,
                     const Plane& ref1, const std::vector<int>& mbin,
                     std::vector<uint32_t>& lowres_costs,
                     std::vector<uint32_t>& intra_costs,
                     std::vector<uint32_t>& accum )
{
    const int mb_count = P.mb_w * P.mb_h;
    lowres_costs.assign( mb_count, 0 );
    intra_costs.assign( mb_count, 0 );
    accum.assign( 6 + 2 * P.mb_h, 0 );

    for( int mb_idx = 0; mb_idx < mb_count; mb_idx++ )
    {
        int mb_x = mb_idx % P.mb_w, mb_y = mb_idx / P.mb_w;
        int base_x = mb_x * 8, base_y = mb_y * 8;
        int mv0x = mbin[mb_idx*6+0], mv0y = mbin[mb_idx*6+1];
        int mv1x = mbin[mb_idx*6+2], mv1y = mbin[mb_idx*6+3];
        int inv_qscale = mbin[mb_idx*6+4];
        int cached_intra = mbin[mb_idx*6+5];

        pixel f[64], r0[64], r1[64];
        for( int y = 0; y < 8; y++ ) for( int x = 0; x < 8; x++ )
        {
            f[y*8+x]  = sample_clamp( fenc, P, base_x+x, base_y+y );
            r0[y*8+x] = sample_clamp( ref0, P, base_x+x+mv0x, base_y+y+mv0y );
            r1[y*8+x] = sample_clamp( ref1, P, base_x+x+mv1x, base_y+y+mv1y );
        }

        const int lowres_penalty = 4; // slicetype.c:542
        int i_icost;
        if( !P.intra_calculated )
        {
            // Build the FDEC_STRIDE neighbour context exactly as
            // slicetype_mb_cost does (slicetype.c:717-729), with the
            // replicated border standing in for plane_expand_border.
            pixel predbuf[9 * FDEC_STRIDE];
            pixel* pix = &predbuf[FDEC_STRIDE + 1];
            for( int i = 0; i < 8; i++ ) pix[-FDEC_STRIDE + i] = sample_clamp( fenc, P, base_x+i, base_y-1 );
            for( int i = 0; i < 8; i++ ) pix[i*FDEC_STRIDE - 1]   = sample_clamp( fenc, P, base_x-1, base_y+i );
            pixel fenc8[8 * FENC_STRIDE];
            for( int y = 0; y < 8; y++ )
                for( int x = 0; x < 8; x++ ) fenc8[y*FENC_STRIDE+x] = f[y*8+x];
            int satds[3];
            intra_mbcmp_x3_8x8c( fenc8, pix, satds, P.use_satd, P.bd_shift );
            int best = std::min( satds[0], std::min( satds[1], satds[2] ) ); // X264_MIN3
            const int intra_penalty = 5 * P.lambda; // slicetype.c:720
            i_icost = ((best + intra_penalty) >> P.bd_shift) + lowres_penalty;
        }
        else
            i_icost = cached_intra;
        intra_costs[mb_idx] = (uint32_t)(uint16_t)i_icost;

        int i_bcost = COST_MAX;
        int list_used = 0;
        if( !P.intra_frame )
        {
            int c0 = mbcmp_ref( P, f, 8, r0, 8 );
            if( mv0x || mv0y ) c0 += 5 * P.lambda; // slicetype.c:696-697
            COPY2_IF_LT( i_bcost, c0, list_used, 1 );
            if( P.bidir )
            {
                int c1 = mbcmp_ref( P, f, 8, r1, 8 );
                if( mv1x || mv1y ) c1 += 5 * P.lambda;
                COPY2_IF_LT( i_bcost, c1, list_used, 2 );

                const int i_bipred_weight = P.weighted_bipred ? 64 - (P.dist_scale >> 2) : 32;
                pixel avg[64];
                for( int i = 0; i < 64; i++ )
                {
                    if( i_bipred_weight == 32 )
                        avg[i] = (r0[i] + r1[i] + 1) >> 1; // pixel_avg_wxh
                    else
                        avg[i] = clip_pixel_( (r0[i]*i_bipred_weight + r1[i]*(64-i_bipred_weight) + (1<<5)) >> 6, P.bd_shift );
                }
                int i_cost = 5 * P.lambda + mbcmp_ref( P, f, 8, avg, 8 ); // TRY_BIDIR(...,5)
                COPY2_IF_LT( i_bcost, i_cost, list_used, 3 );
            }
        }
        i_bcost = (i_bcost >> P.bd_shift) + lowres_penalty; // slicetype.c:758

        int b_intra = 0;
        if( !P.bidir )
        {
            if( i_icost < i_bcost )
            {
                i_bcost = i_icost;
                list_used = 0;
                b_intra = 1;
            }
        }
        lowres_costs[mb_idx] = (uint32_t)( std::min( i_bcost, LOWRES_COST_MASK )
                                           + (list_used << LOWRES_COST_SHIFT) );

        int b_frame_score_mb = (mb_x > 0 && mb_x < P.mb_w - 1 &&
                                mb_y > 0 && mb_y < P.mb_h - 1) ||
                               P.mb_w <= 2 || P.mb_h <= 2;
        int i_icost_aq = i_icost;
        if( P.aq_mode ) i_icost_aq = (i_icost_aq * inv_qscale + 128) >> 8;
        int i_bcost_aq = i_bcost;
        if( P.aq_mode ) i_bcost_aq = (i_bcost_aq * inv_qscale + 128) >> 8;

        if( !P.intra_calculated )
        {
            accum[6 + P.mb_h + mb_y] += (uint32_t)(int32_t)i_icost_aq;
            if( b_frame_score_mb )
            {
                accum[2] += (uint32_t)(int32_t)i_icost;
                accum[3] += (uint32_t)(int32_t)i_icost_aq;
            }
        }
        if( !P.intra_frame )
        {
            accum[6 + mb_y] += (uint32_t)(int32_t)i_bcost_aq;
            if( b_frame_score_mb )
            {
                accum[0] += (uint32_t)(int32_t)i_bcost;
                accum[1] += (uint32_t)(int32_t)i_bcost_aq;
            }
            if( P.is_p1 && b_intra )
                accum[4] += 1;
        }
    }
    // slicetype_frame_cost tail (983-987), applied here for the
    // final-score slot; the shader's mode=1 dispatch does the same.
    uint32_t i_score = accum[0];
    if( !P.is_p1 ) i_score = (uint32_t)((uint64_t)i_score * 100 / (120 + P.bframe_bias));
    accum[5] = i_score;
}

// ================================================================ fixtures
static Plane make_plane( const Params& P, int kind, std::mt19937& rng,
                         const Plane* shifted_from, int shx, int shy )
{
    Plane pl;
    pl.px.assign( (size_t)P.stride * P.height, 0 );
    int mx = P.bd_shift ? 1023 : 255;
    auto rnd = [&]() { return (int)(rng() % (mx + 1)); };
    for( int y = 0; y < P.height; y++ ) for( int x = 0; x < P.width; x++ )
    {
        int v;
        switch( kind )
        {
        case 0: v = rnd(); break;                                  // random
        case 1: v = 128; break;                                    // flat
        case 2: v = (x + y) & 1 ? mx : 0; break;                   // extremes checker
        case 3: v = (x * 7 + y * 3) % (mx + 1); break;             // gradient
        case 4: v = sample_clamp( *shifted_from, P, x - shx, y - shy ); break; // displaced copy
        case 5: v = (x / 8 + y / 8) % 2 ? mx / 3 : 2 * mx / 3; break; // blocky
        default: v = rnd(); break;
        }
        pl.px[y * P.stride + x] = v;
    }
    return pl;
}

static std::vector<uint32_t> words_of( const Plane& p, const Params& P )
{
    std::vector<uint32_t> w( (size_t)P.stride * P.height );
    for( size_t i = 0; i < w.size(); i++ ) w[i] = (uint32_t)p.px[i];
    return w;
}

int main( int argc, char** argv )
{
    if( argc != 2 ) { std::fprintf( stderr, "usage: %s <frame_lowres.spv>\n", argv[0] ); return 2; }
    byteexact::Gpu gpu;
    std::mt19937 rng( 20261111u );

    long cases = 0, mismatches = 0, words_checked = 0;

    struct Geom { int w, h, pad; };
    Geom geoms[] = { {8,8,0}, {16,16,5}, {24,16,3}, {32,24,0}, {40,8,7}, {8,40,2}, {33,19,4}, {13,11,1} };

    // Systematic sweep: every discrete branch combination on a rotating
    // set of geometries/contents, plus targeted MV extremes.
    for( int iter = 0; iter < 240; iter++ )
    {
        Geom g = geoms[iter % 8];
        Params P;
        P.width = g.w; P.height = g.h; P.stride = g.w + g.pad;
        P.mb_w = (g.w + 7) / 8; P.mb_h = (g.h + 7) / 8;
        { static const int lam[] = {1,5,17,64}; P.lambda = lam[iter % 4]; }
        P.use_satd = (iter >> 2) & 1;
        P.bd_shift = (iter >> 3) & 1 ? 2 : 0;
        P.bidir = (iter >> 4) & 1;
        P.weighted_bipred = (iter >> 5) & 1;
        { static const int ds[] = {0,64,128,173,255}; P.dist_scale = ds[iter % 5]; }
        P.aq_mode = (iter >> 6) & 1;
        P.intra_calculated = (iter >> 7) & 1;
        P.intra_frame = (iter % 13 == 12) ? 1 : 0;
        P.is_p1 = P.bidir ? 0 : ((iter >> 1) & 1);
        if( P.intra_frame ) { P.bidir = 0; P.is_p1 = 1; }
        { static const int bb[] = {0,10,25}; P.bframe_bias = bb[iter % 3]; }

        int fkind = iter % 6; if( fkind == 4 ) fkind = 0; // displaced needs a source plane
        Plane fenc = make_plane( P, fkind, rng, nullptr, 0, 0 );
        int rkind = (iter / 6) % 6;
        Plane ref0, ref1;
        if( iter % 5 == 0 ) // zero-motion identical reference
            ref0 = fenc;
        else if( iter % 5 == 1 ) // displaced copy of fenc
            ref0 = make_plane( P, 4, rng, &fenc, 2, -1 );
        else
            ref0 = make_plane( P, rkind, rng, &fenc, 1, 2 );
        ref1 = (iter % 7 == 0) ? fenc : make_plane( P, (rkind + 3) % 6, rng, &fenc, -2, 1 );

        int mb_count = P.mb_w * P.mb_h;
        std::vector<int> mbin( mb_count * 6 );
        for( int i = 0; i < mb_count; i++ )
        {
            int mode = i % 4;
            int mv0x = mode == 0 ? 0 : (int)(rng() % 7) - 3;
            int mv0y = mode == 0 ? 0 : (int)(rng() % 7) - 3;
            int mv1x = mode == 1 ? 0 : (int)(rng() % 9) - 4;
            int mv1y = mode == 1 ? 0 : (int)(rng() % 9) - 4;
            if( iter % 11 == 0 ) { mv0x = (i & 1) ? 25 : -25; mv0y = (i & 2) ? 18 : -18; } // clamp-exercising
            mbin[i*6+0] = mv0x; mbin[i*6+1] = mv0y;
            mbin[i*6+2] = mv1x; mbin[i*6+3] = mv1y;
            mbin[i*6+4] = 64 + (int)(rng() % 320);          // inv_qscale
            mbin[i*6+5] = (int)(rng() % 2000);              // cached intra
        }

        std::vector<uint32_t> exp_cost, exp_intra, exp_acc;
        ref_run( P, fenc, ref0, ref1, mbin, exp_cost, exp_intra, exp_acc );

        std::vector<std::vector<uint32_t>> bufs;
        bufs.push_back( words_of( fenc, P ) );
        bufs.push_back( words_of( ref0, P ) );
        bufs.push_back( words_of( ref1, P ) );
        std::vector<uint32_t> mbinw( mbin.size() );
        for( size_t i = 0; i < mbin.size(); i++ ) mbinw[i] = (uint32_t)mbin[i];
        bufs.push_back( mbinw );
        bufs.push_back( std::vector<uint32_t>( mb_count, 0xdeadbeefu ) );
        bufs.push_back( std::vector<uint32_t>( mb_count, 0xdeadbeefu ) );
        bufs.push_back( std::vector<uint32_t>( 6 + 2 * P.mb_h, 0 ) );

        std::vector<uint32_t> push = {
            0, (uint32_t)P.mb_w, (uint32_t)P.mb_h, (uint32_t)P.stride,
            (uint32_t)P.height, (uint32_t)P.width, (uint32_t)P.height,
            (uint32_t)P.lambda, (uint32_t)P.use_satd, (uint32_t)P.bd_shift,
            (uint32_t)P.bidir, (uint32_t)P.weighted_bipred, (uint32_t)P.dist_scale,
            (uint32_t)P.aq_mode, (uint32_t)P.intra_calculated, (uint32_t)P.intra_frame,
            (uint32_t)P.is_p1, (uint32_t)P.bframe_bias };
        gpu.run( argv[1], bufs, push, (mb_count + 63) / 64 );

        // mode=1: finalise score slot accum[5]
        std::vector<uint32_t> push1 = push; push1[0] = 1;
        gpu.run( argv[1], bufs, push1, 1 );

        cases++;
        auto cmp = [&]( const char* name, const std::vector<uint32_t>& got,
                        const std::vector<uint32_t>& exp ) {
            for( size_t i = 0; i < exp.size(); i++ )
            {
                words_checked++;
                if( got[i] != exp[i] )
                {
                    if( mismatches < 10 )
                        std::fprintf( stderr, "case %ld %s[%zu]: got %u exp %u\n",
                                      cases, name, i, got[i], exp[i] );
                    mismatches++;
                }
            }
        };
        cmp( "lowres_costs", bufs[4], exp_cost );
        cmp( "i_intra_cost", bufs[5], exp_intra );
        cmp( "accum", bufs[6], exp_acc );
    }

    std::printf( "frame_lowres_parity: %ld cases, %ld words compared, %ld mismatches\n",
                 cases, words_checked, mismatches );
    if( mismatches ) { std::printf( "FAIL\n" ); return 1; }
    std::printf( "PASS\n" );
    return 0;
}
