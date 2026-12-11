// Byte-exact parity driver for deblock_frame_sched.comp.
// C reference: edge primitives, tables, deblock_strength_c,
// macroblock_cache_load_neighbours_deblock and x264_frame_deblock_row
// copied from x264-vulkan/common/deblock.c (see README for the few
// adaptation lines: per-MB strength storage = sliced_threads form,
// stub prefetch, stub effective-qp reset with mb_info == NULL).
#include "../harness/parity_harness.hpp"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <vector>

using pixel = uint8_t;
#define QP_BD_OFFSET 0
#define X264_MIN(a,b) ((a)<(b)?(a):(b))
#define X264_MAX(a,b) ((a)>(b)?(a):(b))
static inline int x264_clip3(int v,int lo,int hi){ return v<lo?lo:v>hi?hi:v; }
static inline int x264_clip_pixel(int v){ return x264_clip3(v,0,255); }
#define M32(p) (*(uint32_t*)(p))

// ---- verbatim tables from common/deblock.c ----
static const uint8_t i_alpha_table[52+12*3] =
{
     0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,
     0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,
     0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,
     0,  0,  0,  0,  4,  4,  5,  6,
     7,  8,  9, 10, 12, 13, 15, 17, 20, 22,
    25, 28, 32, 36, 40, 45, 50, 56, 63, 71,
    80, 90,101,113,127,144,162,182,203,226,
   255,255,
   255,255,255,255,255,255,255,255,255,255,255,255,
};
static const uint8_t i_beta_table[52+12*3] =
{
     0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,
     0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,
     0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,
     0,  0,  0,  0,  2,  2,  2,  3, 3, 3, 3, 4,
     4,  4,  6,  6,  7,  7,  8,  8,  9,  9, 10, 10,
    11, 11, 12, 12, 13, 13, 14, 14, 15, 15, 16, 16,
    17, 17, 18, 18, 18, 18, 18, 18, 18, 18, 18, 18,
    18, 18, 18, 18
};
static const int8_t i_tc0_table[52+12*3][4] =
{
    {-1, 0, 0, 0 }, {-1, 0, 0, 0 }, {-1, 0, 0, 0 }, {-1, 0, 0, 0 }, {-1, 0, 0, 0 }, {-1, 0, 0, 0 },
    {-1, 0, 0, 0 }, {-1, 0, 0, 0 }, {-1, 0, 0, 0 }, {-1, 0, 0, 0 }, {-1, 0, 0, 0 }, {-1, 0, 0, 0 },
    {-1, 0, 0, 0 }, {-1, 0, 0, 0 }, {-1, 0, 0, 0 }, {-1, 0, 0, 0 }, {-1, 0, 0, 0 }, {-1, 0, 0, 0 },
    {-1, 0, 0, 0 }, {-1, 0, 0, 0 }, {-1, 0, 0, 0 }, {-1, 0, 0, 0 }, {-1, 0, 0, 0 }, {-1, 0, 0, 0 },
    {-1, 0, 0, 0 }, {-1, 0, 0, 0 }, {-1, 0, 0, 0 }, {-1, 0, 0, 0 }, {-1, 0, 0, 0 }, {-1, 0, 0, 0 },
    {-1, 0, 0, 0 }, {-1, 0, 0, 0 }, {-1, 0, 0, 0 }, {-1, 0, 0, 0 }, {-1, 0, 0, 0 }, {-1, 0, 0, 0 },
    {-1, 0, 0, 0 }, {-1, 0, 0, 0 }, {-1, 0, 0, 0 }, {-1, 0, 0, 0 }, {-1, 0, 0, 0 }, {-1, 0, 0, 1 },
    {-1, 0, 0, 1 }, {-1, 0, 0, 1 }, {-1, 0, 0, 1 }, {-1, 0, 1, 1 }, {-1, 0, 1, 1 }, {-1, 1, 1, 1 },
    {-1, 1, 1, 1 }, {-1, 1, 1, 1 }, {-1, 1, 1, 1 }, {-1, 1, 1, 2 }, {-1, 1, 1, 2 }, {-1, 1, 1, 2 },
    {-1, 1, 1, 2 }, {-1, 1, 2, 3 }, {-1, 1, 2, 3 }, {-1, 2, 2, 3 }, {-1, 2, 2, 4 }, {-1, 2, 3, 4 },
    {-1, 2, 3, 4 }, {-1, 3, 3, 5 }, {-1, 3, 4, 6 }, {-1, 3, 4, 6 }, {-1, 4, 5, 7 }, {-1, 4, 5, 8 },
    {-1, 4, 6, 9 }, {-1, 5, 7,10 }, {-1, 6, 8,11 }, {-1, 6, 8,13 }, {-1, 7,10,14 }, {-1, 8,11,16 },
    {-1, 9,12,18 }, {-1,10,13,20 }, {-1,11,15,23 }, {-1,13,17,25 },
    {-1,13,17,25 }, {-1,13,17,25 }, {-1,13,17,25 }, {-1,13,17,25 }, {-1,13,17,25 }, {-1,13,17,25 },
    {-1,13,17,25 }, {-1,13,17,25 }, {-1,13,17,25 }, {-1,13,17,25 }, {-1,13,17,25 }, {-1,13,17,25 },
};
#define alpha_table(x) i_alpha_table[(x)+24]
#define beta_table(x)  i_beta_table[(x)+24]
#define tc0_table(x)   i_tc0_table[(x)+24]

// ---- verbatim edge primitives from common/deblock.c ----
static void deblock_edge_luma_c( pixel *pix, intptr_t xstride, int alpha, int beta, int8_t tc0 )
{
    int p2 = pix[-3*xstride];
    int p1 = pix[-2*xstride];
    int p0 = pix[-1*xstride];
    int q0 = pix[ 0*xstride];
    int q1 = pix[ 1*xstride];
    int q2 = pix[ 2*xstride];

    if( abs( p0 - q0 ) < alpha && abs( p1 - p0 ) < beta && abs( q1 - q0 ) < beta )
    {
        int tc = tc0;
        int delta;
        if( abs( p2 - p0 ) < beta )
        {
            if( tc0 )
                pix[-2*xstride] = p1 + x264_clip3( (( p2 + ((p0 + q0 + 1) >> 1)) >> 1) - p1, -tc0, tc0 );
            tc++;
        }
        if( abs( q2 - q0 ) < beta )
        {
            if( tc0 )
                pix[ 1*xstride] = q1 + x264_clip3( (( q2 + ((p0 + q0 + 1) >> 1)) >> 1) - q1, -tc0, tc0 );
            tc++;
        }

        delta = x264_clip3( (((q0 - p0 ) * 4) + (p1 - q1) + 4) >> 3, -tc, tc );
        pix[-1*xstride] = x264_clip_pixel( p0 + delta );
        pix[ 0*xstride] = x264_clip_pixel( q0 - delta );
    }
}
static inline void deblock_luma_c( pixel *pix, intptr_t xstride, intptr_t ystride, int alpha, int beta, int8_t *tc0 )
{
    for( int i = 0; i < 4; i++ )
    {
        if( tc0[i] < 0 )
        {
            pix += 4*ystride;
            continue;
        }
        for( int d = 0; d < 4; d++, pix += ystride )
            deblock_edge_luma_c( pix, xstride, alpha, beta, tc0[i] );
    }
}
static void deblock_h_luma_mbaff_c( pixel *pix, intptr_t stride, int alpha, int beta, int8_t *tc0 )
{
    for( int d = 0; d < 8; d++, pix += stride )
        deblock_edge_luma_c( pix, 1, alpha, beta, tc0[d>>1] );
}
static void deblock_v_luma_c( pixel *pix, intptr_t stride, int alpha, int beta, int8_t *tc0 )
{
    deblock_luma_c( pix, stride, 1, alpha, beta, tc0 );
}
static void deblock_h_luma_c( pixel *pix, intptr_t stride, int alpha, int beta, int8_t *tc0 )
{
    deblock_luma_c( pix, 1, stride, alpha, beta, tc0 );
}

static void deblock_edge_chroma_c( pixel *pix, intptr_t xstride, int alpha, int beta, int8_t tc )
{
    int p1 = pix[-2*xstride];
    int p0 = pix[-1*xstride];
    int q0 = pix[ 0*xstride];
    int q1 = pix[ 1*xstride];

    if( abs( p0 - q0 ) < alpha && abs( p1 - p0 ) < beta && abs( q1 - q0 ) < beta )
    {
        int delta = x264_clip3( (((q0 - p0 ) * 4) + (p1 - q1) + 4) >> 3, -tc, tc );
        pix[-1*xstride] = x264_clip_pixel( p0 + delta );
        pix[ 0*xstride] = x264_clip_pixel( q0 - delta );
    }
}
static void deblock_chroma_c( pixel *pix, int height, intptr_t xstride, intptr_t ystride, int alpha, int beta, int8_t *tc0 )
{
    for( int i = 0; i < 4; i++ )
    {
        int tc = tc0[i];
        if( tc <= 0 )
        {
            pix += height*ystride;
            continue;
        }
        for( int d = 0; d < height; d++, pix += ystride-2 )
            for( int e = 0; e < 2; e++, pix++ )
                deblock_edge_chroma_c( pix, xstride, alpha, beta, tc0[i] );
    }
}
static void deblock_h_chroma_mbaff_c( pixel *pix, intptr_t stride, int alpha, int beta, int8_t *tc0 )
{
    deblock_chroma_c( pix, 1, 2, stride, alpha, beta, tc0 );
}
static void deblock_v_chroma_c( pixel *pix, intptr_t stride, int alpha, int beta, int8_t *tc0 )
{
    deblock_chroma_c( pix, 2, stride, 2, alpha, beta, tc0 );
}
static void deblock_h_chroma_c( pixel *pix, intptr_t stride, int alpha, int beta, int8_t *tc0 )
{
    deblock_chroma_c( pix, 2, 2, stride, alpha, beta, tc0 );
}

static void deblock_edge_luma_intra_c( pixel *pix, intptr_t xstride, int alpha, int beta )
{
    int p2 = pix[-3*xstride];
    int p1 = pix[-2*xstride];
    int p0 = pix[-1*xstride];
    int q0 = pix[ 0*xstride];
    int q1 = pix[ 1*xstride];
    int q2 = pix[ 2*xstride];

    if( abs( p0 - q0 ) < alpha && abs( p1 - p0 ) < beta && abs( q1 - q0 ) < beta )
    {
        if( abs( p0 - q0 ) < ((alpha >> 2) + 2) )
        {
            if( abs( p2 - p0 ) < beta )
            {
                const int p3 = pix[-4*xstride];
                pix[-1*xstride] = ( p2 + 2*p1 + 2*p0 + 2*q0 + q1 + 4 ) >> 3;
                pix[-2*xstride] = ( p2 + p1 + p0 + q0 + 2 ) >> 2;
                pix[-3*xstride] = ( 2*p3 + 3*p2 + p1 + p0 + q0 + 4 ) >> 3;
            }
            else
                pix[-1*xstride] = ( 2*p1 + p0 + q1 + 2 ) >> 2;
            if( abs( q2 - q0 ) < beta )
            {
                const int q3 = pix[3*xstride];
                pix[0*xstride] = ( p1 + 2*p0 + 2*q0 + 2*q1 + q2 + 4 ) >> 3;
                pix[1*xstride] = ( p0 + q0 + q1 + q2 + 2 ) >> 2;
                pix[2*xstride] = ( 2*q3 + 3*q2 + q1 + q0 + p0 + 4 ) >> 3;
            }
            else
                pix[0*xstride] = ( 2*q1 + q0 + p1 + 2 ) >> 2;
        }
        else
        {
            pix[-1*xstride] = ( 2*p1 + p0 + q1 + 2 ) >> 2;
            pix[ 0*xstride] = ( 2*q1 + q0 + p1 + 2 ) >> 2;
        }
    }
}
static inline void deblock_luma_intra_c( pixel *pix, intptr_t xstride, intptr_t ystride, int alpha, int beta )
{
    for( int d = 0; d < 16; d++, pix += ystride )
        deblock_edge_luma_intra_c( pix, xstride, alpha, beta );
}
static void deblock_h_luma_intra_mbaff_c( pixel *pix, intptr_t ystride, int alpha, int beta )
{
    for( int d = 0; d < 8; d++, pix += ystride )
        deblock_edge_luma_intra_c( pix, 1, alpha, beta );
}
static void deblock_v_luma_intra_c( pixel *pix, intptr_t stride, int alpha, int beta )
{
    deblock_luma_intra_c( pix, stride, 1, alpha, beta );
}
static void deblock_h_luma_intra_c( pixel *pix, intptr_t stride, int alpha, int beta )
{
    deblock_luma_intra_c( pix, 1, stride, alpha, beta );
}

static void deblock_edge_chroma_intra_c( pixel *pix, intptr_t xstride, int alpha, int beta )
{
    int p1 = pix[-2*xstride];
    int p0 = pix[-1*xstride];
    int q0 = pix[ 0*xstride];
    int q1 = pix[ 1*xstride];

    if( abs( p0 - q0 ) < alpha && abs( p1 - p0 ) < beta && abs( q1 - q0 ) < beta )
    {
        pix[-1*xstride] = (2*p1 + p0 + q1 + 2) >> 2;
        pix[ 0*xstride] = (2*q1 + q0 + p1 + 2) >> 2;
    }
}
static void deblock_chroma_intra_c( pixel *pix, int width, int height, intptr_t xstride, intptr_t ystride, int alpha, int beta )
{
    for( int d = 0; d < height; d++, pix += ystride-2 )
        for( int e = 0; e < width; e++, pix++ )
            deblock_edge_chroma_intra_c( pix, xstride, alpha, beta );
}
static void deblock_h_chroma_intra_mbaff_c( pixel *pix, intptr_t stride, int alpha, int beta )
{
    deblock_chroma_intra_c( pix, 2, 4, 2, stride, alpha, beta );
}
static void deblock_v_chroma_intra_c( pixel *pix, intptr_t stride, int alpha, int beta )
{
    deblock_chroma_intra_c( pix, 1, 16, stride, 2, alpha, beta );
}
static void deblock_h_chroma_intra_c( pixel *pix, intptr_t stride, int alpha, int beta )
{
    deblock_chroma_intra_c( pix, 2, 8, 2, stride, alpha, beta );
}


// ---- verbatim deblock_strength_c (common/deblock.c) ----
#define X264_SCAN8_LUMA_SIZE (5*8)
#define X264_SCAN8_SIZE (X264_SCAN8_LUMA_SIZE*3)
#define X264_SCAN8_0 (4+1*8)
static void deblock_strength_c( uint8_t nnz[X264_SCAN8_SIZE], int8_t ref[2][X264_SCAN8_LUMA_SIZE],
                                int16_t mv[2][X264_SCAN8_LUMA_SIZE][2], uint8_t bs[2][8][4], int mvy_limit,
                                int bframe )
{
    for( int dir = 0; dir < 2; dir++ )
    {
        int s1 = dir ? 1 : 8;
        int s2 = dir ? 8 : 1;
        for( int edge = 0; edge < 4; edge++ )
            for( int i = 0, loc = X264_SCAN8_0+edge*s2; i < 4; i++, loc += s1 )
            {
                int locn = loc - s2;
                if( nnz[loc] || nnz[locn] )
                    bs[dir][edge][i] = 2;
                else if( ref[0][loc] != ref[0][locn] ||
                         abs( mv[0][loc][0] - mv[0][locn][0] ) >= 4 ||
                         abs( mv[0][loc][1] - mv[0][locn][1] ) >= mvy_limit ||
                        (bframe && (ref[1][loc] != ref[1][locn] ||
                         abs( mv[1][loc][0] - mv[1][locn][0] ) >= 4 ||
                         abs( mv[1][loc][1] - mv[1][locn][1] ) >= mvy_limit )))
                {
                    bs[dir][edge][i] = 1;
                }
                else
                    bs[dir][edge][i] = 0;
            }
    }
}

// ---- minimal h stub so the frame functions below stay verbatim ----
enum { I_4x4=1, I_16x16=2, I_8x8=3, I_PCM=4, P_L0=7, D_16x16=16 };
#define IS_INTRA(type) ( (type) == I_4x4 || (type) == I_8x8 || (type) == I_16x16 || (type) == I_PCM )
#define MB_LEFT 1
#define MB_TOP 2
#define CHROMA_420 1
#define CHROMA_422 2
#define CHROMA_444 3
#define X264_MBINFO_CONSTANT 1

typedef void (*pf_inter_t)(pixel*,intptr_t,int,int,int8_t*);
typedef void (*pf_intra_t)(pixel*,intptr_t,int,int);
struct FdecS { pixel *plane[3]; int i_stride[3]; void *mb_info; int *effective_qp; };
struct PpsS { int i_chroma_qp_index_offset; };
struct H {
    struct { int i_disable_deblocking_filter_idc; int i_alpha_c0_offset; int i_beta_offset; int b_mbaff; } sh;
    struct { int b_interlaced; int b_sliced_threads; } param;
    PpsS *pps;
    struct {
        int i_mb_width, i_mb_stride, i_neighbour, i_mb_xy, b_interlaced, i_mb_top_y, i_mb_top_xy;
        int i_mb_left_xy[2];
        int *slice_table, *field, *qp, *type, *mb_transform_size, *partition, *cbp;
    } mb;
    FdecS *fdec;
    struct {
        pf_inter_t deblock_luma[2], deblock_chroma[2], deblock_luma_mbaff, deblock_chroma_mbaff;
        pf_intra_t deblock_luma_intra[2], deblock_chroma_intra[2], deblock_luma_intra_mbaff, deblock_chroma_intra_mbaff;
    } loopf;
    const uint8_t *chroma_qp_table;
    uint8_t *bs_all; // adaptation: sliced_threads per-MB storage, 64 bytes/MB
};
#define SLICE_MBAFF h->sh.b_mbaff
#define MB_INTERLACED h->mb.b_interlaced
#define PARAM_INTERLACED h->param.b_interlaced
#define CHROMA_FORMAT 1
#define CHROMA444 0
#define CHROMA_V_SHIFT 1
static void x264_prefetch_fenc( H*, void*, int, int ) {}

static long long g_edgeCalls=0, g_intraEdgeCalls=0, g_mbaffLeft=0, g_mbaffTop=0, g_sliceSkipCandidates=0;
static void deblock_edge( H *h, pixel *pix, intptr_t i_stride, uint8_t bS[4], int i_qp,
                                        int a, int b, int b_chroma, pf_inter_t pf_inter )
{
    (void)h; g_edgeCalls++;
    int index_a = i_qp + a;
    int index_b = i_qp + b;
    int alpha = alpha_table(index_a) << (8-8);
    int beta  = beta_table(index_b) << (8-8);
    int8_t tc[4];

    if( !M32(bS) || !alpha || !beta )
        return;

    tc[0] = (tc0_table(index_a)[bS[0]] * (1 << (8-8))) + b_chroma;
    tc[1] = (tc0_table(index_a)[bS[1]] * (1 << (8-8))) + b_chroma;
    tc[2] = (tc0_table(index_a)[bS[2]] * (1 << (8-8))) + b_chroma;
    tc[3] = (tc0_table(index_a)[bS[3]] * (1 << (8-8))) + b_chroma;

    pf_inter( pix, i_stride, alpha, beta, tc );
}

static void deblock_edge_intra( H *h, pixel *pix, intptr_t i_stride, uint8_t bS[4], int i_qp,
                                              int a, int b, int b_chroma, pf_intra_t pf_intra )
{
    (void)h; (void)bS; (void)b_chroma; g_intraEdgeCalls++;
    int index_a = i_qp + a;
    int index_b = i_qp + b;
    int alpha = alpha_table(index_a) << (8-8);
    int beta  = beta_table(index_b) << (8-8);

    if( !alpha || !beta )
        return;

    pf_intra( pix, i_stride, alpha, beta );
}

// ---- verbatim macroblock_cache_load_neighbours_deblock ----
static void macroblock_cache_load_neighbours_deblock( H *h, int mb_x, int mb_y )
{
    int deblock_on_slice_edges = h->sh.i_disable_deblocking_filter_idc != 2;

    h->mb.i_neighbour = 0;
    h->mb.i_mb_xy = mb_y * h->mb.i_mb_stride + mb_x;
    h->mb.b_interlaced = PARAM_INTERLACED && h->mb.field[h->mb.i_mb_xy];
    h->mb.i_mb_top_y = mb_y - (1 << MB_INTERLACED);
    h->mb.i_mb_top_xy = mb_x + h->mb.i_mb_stride*h->mb.i_mb_top_y;
    h->mb.i_mb_left_xy[1] =
    h->mb.i_mb_left_xy[0] = h->mb.i_mb_xy - 1;
    if( SLICE_MBAFF )
    {
        if( mb_y&1 )
        {
            if( mb_x && h->mb.field[h->mb.i_mb_xy - 1] != MB_INTERLACED )
                h->mb.i_mb_left_xy[0] -= h->mb.i_mb_stride;
        }
        else
        {
            if( h->mb.i_mb_top_xy >= 0 && MB_INTERLACED && !h->mb.field[h->mb.i_mb_top_xy] )
            {
                h->mb.i_mb_top_xy += h->mb.i_mb_stride;
                h->mb.i_mb_top_y++;
            }
            if( mb_x && h->mb.field[h->mb.i_mb_xy - 1] != MB_INTERLACED )
                h->mb.i_mb_left_xy[1] += h->mb.i_mb_stride;
        }
    }

    if( mb_x > 0 && (deblock_on_slice_edges ||
        h->mb.slice_table[h->mb.i_mb_left_xy[0]] == h->mb.slice_table[h->mb.i_mb_xy]) )
        h->mb.i_neighbour |= MB_LEFT;
    if( mb_y > MB_INTERLACED && (deblock_on_slice_edges
        || h->mb.slice_table[h->mb.i_mb_top_xy] == h->mb.slice_table[h->mb.i_mb_xy]) )
        h->mb.i_neighbour |= MB_TOP;
}

// ---- verbatim x264_frame_deblock_row (4:2:0 slice of branches; prefetch stubbed,
//      bs storage per-MB sliced_threads form, effective-qp reset inert) ----
static void x264_frame_deblock_row( H *h, int mb_y )
{
    int b_interlaced = SLICE_MBAFF;
    int a = h->sh.i_alpha_c0_offset - QP_BD_OFFSET;
    int b = h->sh.i_beta_offset - QP_BD_OFFSET;
    int qp_thresh = 15 - X264_MIN( a, b ) - X264_MAX( 0, h->pps->i_chroma_qp_index_offset );
    int stridey   = h->fdec->i_stride[0];
    int strideuv  = h->fdec->i_stride[1];
    int chroma_format = CHROMA_FORMAT;
    int chroma444 = CHROMA444;
    int chroma_height = 16 >> CHROMA_V_SHIFT;
    intptr_t uvdiff = chroma444 ? h->fdec->plane[2] - h->fdec->plane[1] : 1;

    for( int mb_x = 0; mb_x < h->mb.i_mb_width; mb_x += (~b_interlaced | mb_y)&1, mb_y ^= b_interlaced )
    {
        x264_prefetch_fenc( h, nullptr, mb_x, mb_y );
        macroblock_cache_load_neighbours_deblock( h, mb_x, mb_y );

        int mb_xy = h->mb.i_mb_xy;
        int transform_8x8 = h->mb.mb_transform_size[mb_xy];
        int intra_cur = IS_INTRA( h->mb.type[mb_xy] );
        uint8_t (*bs)[8][4] = (uint8_t(*)[8][4])(h->bs_all + 64*mb_xy); /* sliced_threads form */

        pixel *pixy = h->fdec->plane[0] + 16*mb_y*stridey  + 16*mb_x;
        pixel *pixuv = CHROMA_FORMAT ? h->fdec->plane[1] + chroma_height*mb_y*strideuv + 16*mb_x : nullptr;

        if( mb_y & MB_INTERLACED )
        {
            pixy -= 15*stridey;
            if( CHROMA_FORMAT )
                pixuv -= (chroma_height-1)*strideuv;
        }

        int stride2y  = stridey << MB_INTERLACED;
        int stride2uv = strideuv << MB_INTERLACED;
        int qp = h->mb.qp[mb_xy];
        int qpc = h->chroma_qp_table[qp];
        int first_edge_only = (h->mb.partition[mb_xy] == D_16x16 && !h->mb.cbp[mb_xy] && !intra_cur) || qp <= qp_thresh;

        #define FILTER( intra, dir, edge, qp, chroma_qp )\
        do\
        {\
            if( !(edge & 1) || !transform_8x8 )\
            {\
                deblock_edge##intra( h, pixy + 4*edge*(dir?stride2y:1),\
                                     stride2y, bs[dir][edge], qp, a, b, 0,\
                                     h->loopf.deblock_luma##intra[dir] );\
                if( chroma_format == CHROMA_444 )\
                {\
                    deblock_edge##intra( h, pixuv          + 4*edge*(dir?stride2uv:1),\
                                         stride2uv, bs[dir][edge], chroma_qp, a, b, 0,\
                                         h->loopf.deblock_luma##intra[dir] );\
                    deblock_edge##intra( h, pixuv + uvdiff + 4*edge*(dir?stride2uv:1),\
                                         stride2uv, bs[dir][edge], chroma_qp, a, b, 0,\
                                         h->loopf.deblock_luma##intra[dir] );\
                }\
                else if( chroma_format == CHROMA_420 && !(edge & 1) )\
                {\
                    deblock_edge##intra( h, pixuv + edge*(dir?2*stride2uv:4),\
                                         stride2uv, bs[dir][edge], chroma_qp, a, b, 1,\
                                         h->loopf.deblock_chroma##intra[dir] );\
                }\
            }\
            if( chroma_format == CHROMA_422 && (dir || !(edge & 1)) )\
            {\
                deblock_edge##intra( h, pixuv + edge*(dir?4*stride2uv:4),\
                                     stride2uv, bs[dir][edge], chroma_qp, a, b, 1,\
                                     h->loopf.deblock_chroma##intra[dir] );\
            }\
        } while( 0 )

        if( h->mb.i_neighbour & MB_LEFT )
        {
            if( b_interlaced && h->mb.field[h->mb.i_mb_left_xy[0]] != MB_INTERLACED )
            { g_mbaffLeft++;
                int luma_qp[2];
                int chroma_qp[2];
                int left_qp[2];
                pf_inter_t luma_deblock = h->loopf.deblock_luma_mbaff;
                pf_inter_t chroma_deblock = h->loopf.deblock_chroma_mbaff;
                pf_intra_t luma_intra_deblock = h->loopf.deblock_luma_intra_mbaff;
                pf_intra_t chroma_intra_deblock = h->loopf.deblock_chroma_intra_mbaff;
                int c = chroma444 ? 0 : 1;

                left_qp[0] = h->mb.qp[h->mb.i_mb_left_xy[0]];
                luma_qp[0] = (qp + left_qp[0] + 1) >> 1;
                chroma_qp[0] = (qpc + h->chroma_qp_table[left_qp[0]] + 1) >> 1;
                if( intra_cur || IS_INTRA( h->mb.type[h->mb.i_mb_left_xy[0]] ) )
                {
                    deblock_edge_intra( h, pixy,           2*stridey,  bs[0][0], luma_qp[0],   a, b, 0, luma_intra_deblock );
                    if( chroma_format )
                    {
                        deblock_edge_intra( h, pixuv,          2*strideuv, bs[0][0], chroma_qp[0], a, b, c, chroma_intra_deblock );
                        if( chroma444 )
                            deblock_edge_intra( h, pixuv + uvdiff, 2*strideuv, bs[0][0], chroma_qp[0], a, b, c, chroma_intra_deblock );
                    }
                }
                else
                {
                    deblock_edge( h, pixy,           2*stridey,  bs[0][0], luma_qp[0],   a, b, 0, luma_deblock );
                    if( chroma_format )
                    {
                        deblock_edge( h, pixuv,          2*strideuv, bs[0][0], chroma_qp[0], a, b, c, chroma_deblock );
                        if( chroma444 )
                            deblock_edge( h, pixuv + uvdiff, 2*strideuv, bs[0][0], chroma_qp[0], a, b, c, chroma_deblock );
                    }
                }

                int offy = MB_INTERLACED ? 4 : 0;
                int offuv = MB_INTERLACED ? 4-CHROMA_V_SHIFT : 0;
                left_qp[1] = h->mb.qp[h->mb.i_mb_left_xy[1]];
                luma_qp[1] = (qp + left_qp[1] + 1) >> 1;
                chroma_qp[1] = (qpc + h->chroma_qp_table[left_qp[1]] + 1) >> 1;
                if( intra_cur || IS_INTRA( h->mb.type[h->mb.i_mb_left_xy[1]] ) )
                {
                    deblock_edge_intra( h, pixy           + (stridey<<offy),   2*stridey,  bs[0][4], luma_qp[1],   a, b, 0, luma_intra_deblock );
                    if( chroma_format )
                    {
                        deblock_edge_intra( h, pixuv          + (strideuv<<offuv), 2*strideuv, bs[0][4], chroma_qp[1], a, b, c, chroma_intra_deblock );
                        if( chroma444 )
                            deblock_edge_intra( h, pixuv + uvdiff + (strideuv<<offuv), 2*strideuv, bs[0][4], chroma_qp[1], a, b, c, chroma_intra_deblock );
                    }
                }
                else
                {
                    deblock_edge( h, pixy           + (stridey<<offy),   2*stridey,  bs[0][4], luma_qp[1],   a, b, 0, luma_deblock );
                    if( chroma_format )
                    {
                        deblock_edge( h, pixuv          + (strideuv<<offuv), 2*strideuv, bs[0][4], chroma_qp[1], a, b, c, chroma_deblock );
                        if( chroma444 )
                            deblock_edge( h, pixuv + uvdiff + (strideuv<<offuv), 2*strideuv, bs[0][4], chroma_qp[1], a, b, c, chroma_deblock );
                    }
                }
            }
            else
            {
                int qpl = h->mb.qp[h->mb.i_mb_xy-1];
                int qp_left = (qp + qpl + 1) >> 1;
                int qpc_left = (qpc + h->chroma_qp_table[qpl] + 1) >> 1;
                int intra_left = IS_INTRA( h->mb.type[h->mb.i_mb_xy-1] );
                int intra_deblock = intra_cur || intra_left;

                if( h->fdec->mb_info && M32( bs[0][0] ) )
                {
#define RESET_EFFECTIVE_QP(xy) h->fdec->effective_qp[xy] |= 0xff * !!(h->fdec->mb_info && false)
                    RESET_EFFECTIVE_QP(mb_xy);
                    RESET_EFFECTIVE_QP(h->mb.i_mb_left_xy[0]);
                }

                if( intra_deblock )
                    FILTER( _intra, 0, 0, qp_left, qpc_left );
                else
                    FILTER(       , 0, 0, qp_left, qpc_left );
            }
        }
        if( !first_edge_only )
        {
            FILTER( , 0, 1, qp, qpc );
            FILTER( , 0, 2, qp, qpc );
            FILTER( , 0, 3, qp, qpc );
        }

        if( h->mb.i_neighbour & MB_TOP )
        {
            if( b_interlaced && !(mb_y&1) && !MB_INTERLACED && h->mb.field[h->mb.i_mb_top_xy] )
            { g_mbaffTop++;
                int mbn_xy = mb_xy - 2 * h->mb.i_mb_stride;

                for( int j = 0; j < 2; j++, mbn_xy += h->mb.i_mb_stride )
                {
                    int qpt = h->mb.qp[mbn_xy];
                    int qp_top = (qp + qpt + 1) >> 1;
                    int qpc_top = (qpc + h->chroma_qp_table[qpt] + 1) >> 1;
                    int intra_top = IS_INTRA( h->mb.type[mbn_xy] );
                    if( intra_cur || intra_top )
                        M32( bs[1][4*j] ) = 0x03030303;

                    deblock_edge( h, pixy      + j*stridey,  2* stridey, bs[1][4*j], qp_top, a, b, 0, h->loopf.deblock_luma[1] );
                    if( chroma444 )
                    {
                        deblock_edge( h, pixuv          + j*strideuv, 2*strideuv, bs[1][4*j], qpc_top, a, b, 0, h->loopf.deblock_luma[1] );
                        deblock_edge( h, pixuv + uvdiff + j*strideuv, 2*strideuv, bs[1][4*j], qpc_top, a, b, 0, h->loopf.deblock_luma[1] );
                    }
                    else if( chroma_format )
                        deblock_edge( h, pixuv          + j*strideuv, 2*strideuv, bs[1][4*j], qpc_top, a, b, 1, h->loopf.deblock_chroma[1] );
                }
            }
            else
            {
                int qpt = h->mb.qp[h->mb.i_mb_top_xy];
                int qp_top = (qp + qpt + 1) >> 1;
                int qpc_top = (qpc + h->chroma_qp_table[qpt] + 1) >> 1;
                int intra_top = IS_INTRA( h->mb.type[h->mb.i_mb_top_xy] );
                int intra_deblock = intra_cur || intra_top;

                if( h->fdec->mb_info && M32( bs[1][0] ) )
                {
                    RESET_EFFECTIVE_QP(mb_xy);
                    RESET_EFFECTIVE_QP(h->mb.i_mb_top_xy);
                }

                if( (!b_interlaced || (!MB_INTERLACED && !h->mb.field[h->mb.i_mb_top_xy])) && intra_deblock )
                {
                    FILTER( _intra, 1, 0, qp_top, qpc_top );
                }
                else
                {
                    if( intra_deblock )
                        M32( bs[1][0] ) = 0x03030303;
                    FILTER(       , 1, 0, qp_top, qpc_top );
                }
            }
        }

        if( !first_edge_only )
        {
            FILTER( , 1, 1, qp, qpc );
            FILTER( , 1, 2, qp, qpc );
            FILTER( , 1, 3, qp, qpc );
        }

        #undef FILTER
    }
}

// ---- fixtures / driver ----
static const uint8_t kChromaQp51[52] = {
    0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,
    29,30,31,32,32,33,34,34,35,35,36,36,37,37,38,38,39,39,39,39,39,39 };
static int chromaQpOf(int qp, int off) {
    int i = qp + off;
    if (i < 0) i = 0; if (i > 51) i = 51;
    return kChromaQp51[i];
}

struct Case {
    const char* name; int mbW, mbH, mbaff, paramInter, disable, aOff, bOff, chromaOff;
    int pixMode, sliceMode, fieldMode, intraMode, qpMode, bframe;
};

int main(int argc, char** argv) {
    if (argc != 2) { std::fprintf(stderr, "usage: %s <spv>\n", argv[0]); return 2; }
    const Case cases[] = {
        // name, W,H, mbaff,param,disable,a,b,chromOff, pix,slice,field,intra,qp,bfr
        {"prog-inter-uniform28",   4,4, 0,0,0, 0,0,0, 0,0,0,0, 0,1},
        {"prog-inter-randomqp",    4,4, 0,0,0, 0,0,0, 1,0,0,0, 2,0},
        {"prog-intra-mix",         5,4, 0,0,0, 2,-3,0, 1,0,0,2, 2,0},
        {"prog-all-intra",         4,4, 0,0,1, 0,0,-2, 0,0,0,1, 1,0},
        {"prog-lowqp-firstedge",   4,4, 0,0,0, 6,6,3, 1,0,0,0, 4,0},
        {"prog-qp51",              4,4, 0,0,0, -6,0,0, 3,0,0,2, 3,0},
        {"prog-slice-h-disable2",  4,4, 0,0,2, 0,0,0, 1,1,0,2, 2,0},
        {"prog-slice-h-disable0",  4,4, 0,0,0, 0,0,0, 1,1,0,2, 2,0},
        {"prog-slice-v-disable2",  5,4, 0,0,2, 0,0,0, 1,2,0,0, 2,0},
        {"prog-slice-row-disable2",4,4, 0,0,2, 0,0,0, 2,3,0,2, 2,0},
        {"prog-constant",          4,4, 0,0,0, 0,0,0, 2,0,0,0, 0,0},
        {"prog-impulse",           4,4, 0,0,0, 0,0,0, 4,0,0,2, 2,0},
        {"prog-wide",              8,4, 0,0,0, 0,0,0, 1,0,0,2, 2,1},
        {"prog-tall",              4,6, 0,0,0, 0,0,0, 1,1,0,2, 2,0},
        {"mbaff-framepairs",       4,4, 1,1,0, 0,0,0, 1,0,0,0, 2,0},
        {"mbaff-fieldpairs",       4,4, 1,1,0, 0,0,0, 1,0,1,0, 2,0},
        {"mbaff-mixedpairs",       4,4, 1,1,0, 0,0,0, 1,0,2,0, 2,1},
        {"mbaff-mixed-intra",      5,4, 1,1,0, 2,-3,0, 1,0,2,2, 2,0},
        {"mbaff-allintra",         4,4, 1,1,1, 0,0,0, 0,0,2,1, 1,0},
        {"mbaff-slice-disable2",   4,4, 1,1,2, 0,0,0, 1,1,2,2, 2,0},
        {"mbaff-slice-disable0",   4,4, 1,1,0, 0,0,0, 1,1,2,2, 2,0},
        {"mbaff-slice-v-disable2", 4,4, 1,1,2, 0,0,0, 1,2,2,0, 2,0},
        {"mbaff-lowqp",            4,4, 1,1,0, 6,6,3, 1,0,2,0, 4,0},
        {"mbaff-qp51-random",      4,6, 1,1,0, -6,-6,-2, 3,0,2,2, 3,0},
        {"mbaff-wide",             8,4, 1,1,0, 0,0,0, 1,0,2,2, 2,1},
        {"mbaff-tall",             4,6, 1,1,0, 0,0,0, 1,0,2,2, 2,0},
        {"prog-chromaoff",         4,4, 0,0,0, 0,0,6, 1,0,0,2, 2,0},
        {"prog-alphaoff-neg",      4,4, 0,0,0, -6,-6,0, 1,0,0,0, 2,0},
    };
    const int nCases = (int)(sizeof(cases)/sizeof(cases[0]));
    long long totalPixels = 0, totalBs = 0;
    int failures = 0;

    byteexact::Gpu gpu;
    for (int ci = 0; ci < nCases; ++ci) {
        const Case& c = cases[ci];
        std::mt19937 rng(1234 + 977*ci);
        int mbW=c.mbW, mbH=c.mbH, nMb=mbW*mbH;
        int strideY = 16*mbW + 32;
        int planeH = 16*mbH + 32;
        int planeSize = strideY * planeH;
        int off = 16*strideY + 16;
        auto fillPlane = [&](int plane)->std::vector<uint8_t>{
            std::vector<uint8_t> p(planeSize);
            for (int y=0;y<planeH;y++) for (int x=0;x<strideY;x++) {
                int v;
                switch (c.pixMode) {
                    case 1: v = 128 + ((x*3+y*5)&31) - 16 + (int)(rng()%5)-2; break; // smooth
                    case 2: v = 100 + 40*plane; break;
                    case 3: v = ((x+y)&1) ? 255 : 0; break;
                    case 4: v = (rng()%97==0) ? 255 : (rng()%97==0?0:128); break;
                    default: v = (int)(rng()&255);
                }
                p[y*strideY+x] = (uint8_t)x264_clip3(v,0,255);
            }
            return p;
        };
        std::vector<uint8_t> Y0=fillPlane(0), U0=fillPlane(1); // U0 = semi-planar interleaved UV

        std::vector<int> qpV(nMb), typeV(nMb), transV(nMb), partV(nMb), cbpV(nMb), sliceV(nMb), fieldV(nMb);
        std::vector<int> qpcV(nMb);
        // field pairs: fieldPair[pairRow][mbx]
        std::vector<std::vector<int>> fieldPair((mbH+1)/2, std::vector<int>(mbW,0));
        for (int pr=0; pr<(mbH+1)/2; pr++) for (int x=0;x<mbW;x++) {
            int f = c.fieldMode==1 ? 1 : c.fieldMode==2 ? (int)(rng()&1) : 0;
            if (c.fieldMode==2 && pr==0 && x==0) f=1;
            if (c.fieldMode==2 && pr==0 && x==1) f=0;
            fieldPair[pr][x]=f;
        }
        for (int y=0;y<mbH;y++) for (int x=0;x<mbW;x++) {
            int i=y*mbW+x;
            int q = c.qpMode==0?28 : c.qpMode==1?12 : c.qpMode==3?51 : c.qpMode==4?(int)(rng()%16) : c.qpMode==5?(int)(rng()%16) : (int)(rng()%52);
            qpV[i]=q; qpcV[i]=chromaQpOf(q,c.chromaOff);
            bool intra = c.intraMode==1 ? true : c.intraMode==2 ? (rng()&1) : c.intraMode==3 ? (((x+y)&1)!=0) : false;
            typeV[i] = intra ? I_16x16 : P_L0;
            transV[i] = (int)(rng()&1);
            partV[i] = (rng()%3==0) ? D_16x16 : 1;
            cbpV[i] = (int)(rng()&1);
            sliceV[i] = c.sliceMode==1 ? (y>=mbH/2?1:0) : c.sliceMode==2 ? (x>=mbW/2?1:0) : c.sliceMode==3 ? y : 0;
            fieldV[i] = c.mbaff ? fieldPair[y/2][x] : 0;
        }

        // strengths: intra internal=3 (macroblock.c early return), else deblock_strength_c
        std::vector<uint8_t> bsAll((size_t)nMb*64, 0);
        for (int i=0;i<nMb;i++) {
            uint8_t* bs = bsAll.data() + 64*i;
            if (IS_INTRA(typeV[i])) {
                for (int d=0;d<2;d++) for (int e=1;e<4;e++) for (int s=0;s<4;s++) bs[(d*8+e)*4+s]=3;
            } else {
                uint8_t nnz[X264_SCAN8_SIZE]; int8_t ref[2][X264_SCAN8_LUMA_SIZE];
                int16_t mv[2][X264_SCAN8_LUMA_SIZE][2];
                for (int k=0;k<X264_SCAN8_SIZE;k++) nnz[k]=(rng()%3==0);
                for (int l=0;l<2;l++) for (int k=0;k<X264_SCAN8_LUMA_SIZE;k++) {
                    ref[l][k]=(int8_t)(rng()%3);
                    mv[l][k][0]=(int16_t)((int)(rng()%17)-8);
                    mv[l][k][1]=(int16_t)((int)(rng()%17)-8);
                    if (k>0 && (rng()%2)) { ref[l][k]=ref[l][k-1]; mv[l][k][0]=mv[l][k-1][0]; mv[l][k][1]=mv[l][k-1][1]; }
                }
                deblock_strength_c(nnz, ref, mv, (uint8_t(*)[8][4])bs, 4, c.bframe);
                for (int s=0;s<4;s++) {
                    bs[(0*8+4)*4+s]=(uint8_t)(rng()%3); // mbaff left second edge slot
                    bs[(1*8+4)*4+s]=(uint8_t)(rng()%3); // mbaff top second edge slot
                }
            }
        }

        // C reference run
        std::vector<uint8_t> Y=Y0, U=U0;
        std::vector<uint8_t> bsC = bsAll;
        {
            H h{};
            h.sh.i_disable_deblocking_filter_idc=c.disable;
            h.sh.i_alpha_c0_offset=c.aOff; h.sh.i_beta_offset=c.bOff; h.sh.b_mbaff=c.mbaff;
            h.param.b_interlaced=c.paramInter; h.param.b_sliced_threads=1;
            static PpsS ppsInst;
            ppsInst.i_chroma_qp_index_offset=c.chromaOff; h.pps=&ppsInst;
            h.mb.i_mb_width=mbW; h.mb.i_mb_stride=mbW;
            h.mb.slice_table=sliceV.data(); h.mb.field=fieldV.data(); h.mb.qp=qpV.data();
            h.mb.type=typeV.data(); h.mb.mb_transform_size=transV.data();
            h.mb.partition=partV.data(); h.mb.cbp=cbpV.data();
            h.bs_all = bsC.data();
            h.loopf.deblock_luma[0]=deblock_h_luma_c; h.loopf.deblock_luma[1]=deblock_v_luma_c;
            h.loopf.deblock_chroma[0]=deblock_h_chroma_c; h.loopf.deblock_chroma[1]=deblock_v_chroma_c;
            h.loopf.deblock_luma_intra[0]=deblock_h_luma_intra_c; h.loopf.deblock_luma_intra[1]=deblock_v_luma_intra_c;
            h.loopf.deblock_chroma_intra[0]=deblock_h_chroma_intra_c; h.loopf.deblock_chroma_intra[1]=deblock_v_chroma_intra_c;
            h.loopf.deblock_luma_mbaff=deblock_h_luma_mbaff_c;
            h.loopf.deblock_chroma_mbaff=deblock_h_chroma_mbaff_c;
            h.loopf.deblock_luma_intra_mbaff=deblock_h_luma_intra_mbaff_c;
            h.loopf.deblock_chroma_intra_mbaff=deblock_h_chroma_intra_mbaff_c;
            static uint8_t ctab[64];
            for (int q=0;q<64;q++) ctab[q]=(uint8_t)chromaQpOf(q,c.chromaOff);
            h.chroma_qp_table=ctab;
            static FdecS fo;
            fo.plane[0]=Y.data()+off; fo.plane[1]=U.data()+off; fo.plane[2]=U.data()+off+1; // UV alias, 420 path uses plane[1] pairs
            fo.i_stride[0]=strideY; fo.i_stride[1]=strideY; fo.i_stride[2]=strideY;
            fo.mb_info=nullptr; fo.effective_qp=nullptr;
            h.fdec = &fo;
            for (int y=0;y<mbH;y+=(c.mbaff?2:1)) x264_frame_deblock_row(&h,y);
        }

        // GPU run
        std::vector<std::vector<uint32_t>> bufs(6);
        auto toWords=[&](const std::vector<uint8_t>& p){ std::vector<uint32_t> w(p.size()); for(size_t i=0;i<p.size();i++) w[i]=p[i]; return w; };
        bufs[0]=toWords(Y0); bufs[1]=toWords(U0); bufs[2]={0u};
        bufs[3].assign(2*nMb,0);
        for (int i=0;i<nMb;i++) {
            bufs[3][2*i] = (uint32_t)qpV[i] | ((uint32_t)qpcV[i]<<8) | ((uint32_t)sliceV[i]<<16) | ((uint32_t)fieldV[i]<<24);
            uint32_t fl=0;
            if (IS_INTRA(typeV[i])) fl|=1; if (transV[i]) fl|=2; if (partV[i]==D_16x16) fl|=4; if (cbpV[i]) fl|=8;
            bufs[3][2*i+1]=fl;
        }
        bufs[4].assign(nMb*16,0);
        for (int i=0;i<nMb*16;i++) {
            uint32_t w=0; for(int s=0;s<4;s++) w |= (uint32_t)bsAll[i*4+s]<<(8*s);
            bufs[4][i]=w;
        }
        bufs[5].assign(88+88+88*4,0);
        for (int i=0;i<88;i++){ bufs[5][i]=i_alpha_table[i]; bufs[5][88+i]=i_beta_table[i]; }
        for (int i=0;i<88;i++) for (int s=0;s<4;s++) bufs[5][176+i*4+s]=(uint32_t)(int32_t)i_tc0_table[i][s];
        std::vector<uint32_t> push = {(uint32_t)mbW,(uint32_t)mbH,(uint32_t)strideY,(uint32_t)strideY,
            (uint32_t)off,(uint32_t)off,(uint32_t)(int32_t)c.aOff,(uint32_t)(int32_t)c.bOff,
            (uint32_t)(int32_t)c.chromaOff,(uint32_t)c.disable,(uint32_t)c.mbaff,(uint32_t)c.paramInter};
        gpu.run(argv[1], bufs, push, 1);

        bool ok=true;
        auto cmpPlane=[&](int b, const std::vector<uint8_t>& ref, const char* nm){
            for (int i=0;i<planeSize;i++) if (bufs[b][i] != ref[i]) {
                std::fprintf(stderr,"FAIL %s plane %s idx %d (x=%d y=%d): gpu %u cpu %u\n", c.name, nm, i, i%strideY, i/strideY, bufs[b][i], ref[i]);
                return false;
            } return true;
        };
        ok &= cmpPlane(0,Y,"Y"); ok &= cmpPlane(1,U,"UV");
        totalPixels += 2LL*planeSize;
        // bs mutations
        for (int i=0;i<nMb;i++) for (int w=0;w<16;w++) {
            uint32_t exp=0; for(int s=0;s<4;s++) exp|=(uint32_t)bsC[i*64+w*4+s]<<(8*s);
            if (bufs[4][i*16+w]!=exp) { std::fprintf(stderr,"FAIL %s bs mb %d word %d: gpu %u cpu %u\n",c.name,i,w,bufs[4][i*16+w],exp); ok=false; }
            totalBs++;
        }
        std::printf("%s %s\n", ok?"PASS":"FAIL", c.name);
        if (!ok) failures++;
    }
    std::printf("cases=%d failures=%d pixelsCompared=%lld bsWordsCompared=%lld edgeCalls=%lld intraEdgeCalls=%lld mbaffLeftSpecial=%lld mbaffTopSpecial=%lld\n", nCases, failures, totalPixels, totalBs, g_edgeCalls, g_intraEdgeCalls, g_mbaffLeft, g_mbaffTop);
    return failures ? 1 : 0;
}
