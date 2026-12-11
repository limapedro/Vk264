// Byte-exact parity driver for byteexact/pixel-scores/pixel_scores.comp
// C references below are COPIED VERBATIM from x264-vulkan/common/pixel.c
// (8-bit scalar _c variants), with minimal type stubs (pixel, FENC_STRIDE,
// FDEC_STRIDE, PIXEL_MAX, XCHG, x264_pixel_function_t fields used).
// Usage: pixel_scores_parity <pixel_scores.spv>

#include "../harness/parity_harness.hpp"

#include <cstdint>
#include <cstring>
#include <iostream>
#include <map>
#include <random>
#include <string>
#include <utility>
#include <tuple>
#include <vector>
#include <algorithm>

// ---- minimal stubs (mirroring x264-vulkan/common/common.h, BIT_DEPTH=8) ----
typedef uint8_t pixel;
#define FENC_STRIDE 16
#define FDEC_STRIDE 32
#define PIXEL_MAX 255
#define X264_MIN(a,b) ((a) < (b) ? (a) : (b))
typedef int (*x264_pixel_cmp_t)( pixel *, intptr_t, pixel *, intptr_t );
enum {
    PIXEL_16x16 = 0, PIXEL_16x8 = 1, PIXEL_8x16 = 2, PIXEL_8x8 = 3,
    PIXEL_8x4 = 4, PIXEL_4x8 = 5, PIXEL_4x4 = 6, PIXEL_4x16 = 7,
};
typedef struct {
    x264_pixel_cmp_t ssd[8];
    void (*ssd_nv12_core)( pixel *pixuv1, intptr_t stride1,
                           pixel *pixuv2, intptr_t stride2, int width, int height,
                           uint64_t *ssd_u, uint64_t *ssd_v );
    void (*ssim_4x4x2_core)( const pixel *pix1, intptr_t stride1,
                             const pixel *pix2, intptr_t stride2, int sums[2][4] );
    float (*ssim_end4)( int sum0[5][4], int sum1[5][4], int width );
} x264_pixel_function_t;

// ================= verbatim from x264-vulkan/common/pixel.c =================
#define PIXEL_SAD_C( name, lx, ly ) \
static int name( pixel *pix1, intptr_t i_stride_pix1,  \
                 pixel *pix2, intptr_t i_stride_pix2 ) \
{                                                   \
    int i_sum = 0;                                  \
    for( int y = 0; y < ly; y++ )                   \
    {                                               \
        for( int x = 0; x < lx; x++ )               \
        {                                           \
            i_sum += abs( pix1[x] - pix2[x] );      \
        }                                           \
        pix1 += i_stride_pix1;                      \
        pix2 += i_stride_pix2;                      \
    }                                               \
    return i_sum;                                   \
}
PIXEL_SAD_C( x264_pixel_sad_16x16, 16, 16 )
PIXEL_SAD_C( x264_pixel_sad_16x8,  16,  8 )
PIXEL_SAD_C( x264_pixel_sad_8x16,   8, 16 )
PIXEL_SAD_C( x264_pixel_sad_8x8,    8,  8 )
PIXEL_SAD_C( x264_pixel_sad_8x4,    8,  4 )
PIXEL_SAD_C( x264_pixel_sad_4x16,   4, 16 )
PIXEL_SAD_C( x264_pixel_sad_4x8,    4,  8 )
PIXEL_SAD_C( x264_pixel_sad_4x4,    4,  4 )

#define PIXEL_SSD_C( name, lx, ly ) \
static int name( pixel *pix1, intptr_t i_stride_pix1,  \
                 pixel *pix2, intptr_t i_stride_pix2 ) \
{                                                   \
    int i_sum = 0;                                  \
    for( int y = 0; y < ly; y++ )                   \
    {                                               \
        for( int x = 0; x < lx; x++ )               \
        {                                           \
            int d = pix1[x] - pix2[x];              \
            i_sum += d*d;                           \
        }                                           \
        pix1 += i_stride_pix1;                      \
        pix2 += i_stride_pix2;                      \
    }                                               \
    return i_sum;                                   \
}
PIXEL_SSD_C( x264_pixel_ssd_16x16, 16, 16 )
PIXEL_SSD_C( x264_pixel_ssd_16x8,  16,  8 )
PIXEL_SSD_C( x264_pixel_ssd_8x16,   8, 16 )
PIXEL_SSD_C( x264_pixel_ssd_8x8,    8,  8 )
PIXEL_SSD_C( x264_pixel_ssd_8x4,    8,  4 )
PIXEL_SSD_C( x264_pixel_ssd_4x16,   4, 16 )
PIXEL_SSD_C( x264_pixel_ssd_4x8,    4,  8 )
PIXEL_SSD_C( x264_pixel_ssd_4x4,    4,  4 )

uint64_t x264_pixel_ssd_wxh( x264_pixel_function_t *pf, pixel *pix1, intptr_t i_pix1,
                             pixel *pix2, intptr_t i_pix2, int i_width, int i_height )
{
    uint64_t i_ssd = 0;
    int y;
    int align = !(((intptr_t)pix1 | (intptr_t)pix2 | i_pix1 | i_pix2) & 15);
#define SSD(size) i_ssd += pf->ssd[size]( pix1 + y*i_pix1 + x, i_pix1, \
                                          pix2 + y*i_pix2 + x, i_pix2 );
    for( y = 0; y < i_height-15; y += 16 )
    {
        int x = 0;
        if( align )
            for( ; x < i_width-15; x += 16 )
                SSD(PIXEL_16x16);
        for( ; x < i_width-7; x += 8 )
            SSD(PIXEL_8x16);
    }
    if( y < i_height-7 )
        for( int x = 0; x < i_width-7; x += 8 )
            SSD(PIXEL_8x8);
#undef SSD
#define SSD1 { int d = pix1[y*i_pix1+x] - pix2[y*i_pix2+x]; i_ssd += d*d; }
    if( i_width & 7 )
    {
        for( y = 0; y < (i_height & ~7); y++ )
            for( int x = i_width & ~7; x < i_width; x++ )
                SSD1;
    }
    if( i_height & 7 )
    {
        for( y = i_height & ~7; y < i_height; y++ )
            for( int x = 0; x < i_width; x++ )
                SSD1;
    }
#undef SSD1
    return i_ssd;
}

static void pixel_ssd_nv12_core( pixel *pixuv1, intptr_t stride1, pixel *pixuv2, intptr_t stride2,
                                 int width, int height, uint64_t *ssd_u, uint64_t *ssd_v )
{
    *ssd_u = 0, *ssd_v = 0;
    for( int y = 0; y < height; y++, pixuv1+=stride1, pixuv2+=stride2 )
        for( int x = 0; x < width; x++ )
        {
            int du = pixuv1[2*x]   - pixuv2[2*x];
            int dv = pixuv1[2*x+1] - pixuv2[2*x+1];
            *ssd_u += du*du;
            *ssd_v += dv*dv;
        }
}

void x264_pixel_ssd_nv12( x264_pixel_function_t *pf, pixel *pix1, intptr_t i_pix1, pixel *pix2, intptr_t i_pix2,
                          int i_width, int i_height, uint64_t *ssd_u, uint64_t *ssd_v )
{
    pf->ssd_nv12_core( pix1, i_pix1, pix2, i_pix2, i_width&~7, i_height, ssd_u, ssd_v );
    if( i_width&7 )
    {
        uint64_t tmp[2];
        pixel_ssd_nv12_core( pix1+(i_width&~7), i_pix1, pix2+(i_width&~7), i_pix2, i_width&7, i_height, &tmp[0], &tmp[1] );
        *ssd_u += tmp[0];
        *ssd_v += tmp[1];
    }
}

#define PIXEL_VAR_C( name, w, h ) \
static uint64_t name( pixel *pix, intptr_t i_stride ) \
{                                             \
    uint32_t sum = 0, sqr = 0;                \
    for( int y = 0; y < h; y++ )              \
    {                                         \
        for( int x = 0; x < w; x++ )          \
        {                                     \
            sum += pix[x];                    \
            sqr += pix[x] * pix[x];           \
        }                                     \
        pix += i_stride;                      \
    }                                         \
    return sum + ((uint64_t)sqr << 32);       \
}
PIXEL_VAR_C( pixel_var_16x16, 16, 16 )
PIXEL_VAR_C( pixel_var_8x16,   8, 16 )
PIXEL_VAR_C( pixel_var_8x8,    8,  8 )

#define PIXEL_VAR2_C( name, h, shift ) \
static int name( pixel *fenc, pixel *fdec, int ssd[2] ) \
{ \
    int sum_u = 0, sum_v = 0, sqr_u = 0, sqr_v = 0; \
    for( int y = 0; y < h; y++ ) \
    { \
        for( int x = 0; x < 8; x++ ) \
        { \
            int diff_u = fenc[x] - fdec[x]; \
            int diff_v = fenc[x+FENC_STRIDE/2] - fdec[x+FDEC_STRIDE/2]; \
            sum_u += diff_u; \
            sum_v += diff_v; \
            sqr_u += diff_u * diff_u; \
            sqr_v += diff_v * diff_v; \
        } \
        fenc += FENC_STRIDE; \
        fdec += FDEC_STRIDE; \
    } \
    ssd[0] = sqr_u; \
    ssd[1] = sqr_v; \
    return sqr_u - ((int64_t)sum_u * sum_u >> shift) + \
           sqr_v - ((int64_t)sum_v * sum_v >> shift); \
}
PIXEL_VAR2_C( pixel_var2_8x16, 16, 7 )
PIXEL_VAR2_C( pixel_var2_8x8,   8, 6 )

typedef uint16_t sum_t;
typedef uint32_t sum2_t;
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
static inline sum2_t abs2( sum2_t a )
{
    sum2_t s = ((a>>(BITS_PER_SUM-1))&(((sum2_t)1<<BITS_PER_SUM)+1))*((sum_t)-1);
    return (a+s)^s;
}

static int x264_pixel_satd_4x4( pixel *pix1, intptr_t i_pix1, pixel *pix2, intptr_t i_pix2 )
{
    sum2_t tmp[4][2];
    sum2_t a0, a1, a2, a3, b0, b1;
    sum2_t sum = 0;
    for( int i = 0; i < 4; i++, pix1 += i_pix1, pix2 += i_pix2 )
    {
        a0 = (sum2_t)(pix1[0] - pix2[0]);
        a1 = (sum2_t)(pix1[1] - pix2[1]);
        b0 = (a0+a1) + ((a0-a1)<<BITS_PER_SUM);
        a2 = (sum2_t)(pix1[2] - pix2[2]);
        a3 = (sum2_t)(pix1[3] - pix2[3]);
        b1 = (a2+a3) + ((a2-a3)<<BITS_PER_SUM);
        tmp[i][0] = b0 + b1;
        tmp[i][1] = b0 - b1;
    }
    for( int i = 0; i < 2; i++ )
    {
        HADAMARD4( a0, a1, a2, a3, tmp[0][i], tmp[1][i], tmp[2][i], tmp[3][i] );
        a0 = abs2(a0) + abs2(a1) + abs2(a2) + abs2(a3);
        sum += ((sum_t)a0) + (a0>>BITS_PER_SUM);
    }
    return sum >> 1;
}

static int x264_pixel_satd_8x4( pixel *pix1, intptr_t i_pix1, pixel *pix2, intptr_t i_pix2 )
{
    sum2_t tmp[4][4];
    sum2_t a0, a1, a2, a3;
    sum2_t sum = 0;
    for( int i = 0; i < 4; i++, pix1 += i_pix1, pix2 += i_pix2 )
    {
        a0 = (sum2_t)(pix1[0] - pix2[0]) + ((sum2_t)(pix1[4] - pix2[4]) << BITS_PER_SUM);
        a1 = (sum2_t)(pix1[1] - pix2[1]) + ((sum2_t)(pix1[5] - pix2[5]) << BITS_PER_SUM);
        a2 = (sum2_t)(pix1[2] - pix2[2]) + ((sum2_t)(pix1[6] - pix2[6]) << BITS_PER_SUM);
        a3 = (sum2_t)(pix1[3] - pix2[3]) + ((sum2_t)(pix1[7] - pix2[7]) << BITS_PER_SUM);
        HADAMARD4( tmp[i][0], tmp[i][1], tmp[i][2], tmp[i][3], a0,a1,a2,a3 );
    }
    for( int i = 0; i < 4; i++ )
    {
        HADAMARD4( a0, a1, a2, a3, tmp[0][i], tmp[1][i], tmp[2][i], tmp[3][i] );
        sum += abs2(a0) + abs2(a1) + abs2(a2) + abs2(a3);
    }
    return (((sum_t)sum) + (sum>>BITS_PER_SUM)) >> 1;
}

#define PIXEL_SATD_C( w, h, sub )\
static int x264_pixel_satd_##w##x##h( pixel *pix1, intptr_t i_pix1, pixel *pix2, intptr_t i_pix2 )\
{\
    int sum = sub( pix1, i_pix1, pix2, i_pix2 )\
            + sub( pix1+4*i_pix1, i_pix1, pix2+4*i_pix2, i_pix2 );\
    if( w==16 )\
        sum+= sub( pix1+8, i_pix1, pix2+8, i_pix2 )\
            + sub( pix1+8+4*i_pix1, i_pix1, pix2+8+4*i_pix2, i_pix2 );\
    if( h==16 )\
        sum+= sub( pix1+8*i_pix1, i_pix1, pix2+8*i_pix2, i_pix2 )\
            + sub( pix1+12*i_pix1, i_pix1, pix2+12*i_pix2, i_pix2 );\
    if( w==16 && h==16 )\
        sum+= sub( pix1+8+8*i_pix1, i_pix1, pix2+8+8*i_pix2, i_pix2 )\
            + sub( pix1+8+12*i_pix1, i_pix1, pix2+8+12*i_pix2, i_pix2 );\
    return sum;\
}
PIXEL_SATD_C( 16, 16, x264_pixel_satd_8x4 )
PIXEL_SATD_C( 16, 8,  x264_pixel_satd_8x4 )
PIXEL_SATD_C( 8,  16, x264_pixel_satd_8x4 )
PIXEL_SATD_C( 8,  8,  x264_pixel_satd_8x4 )
PIXEL_SATD_C( 4,  16, x264_pixel_satd_4x4 )
PIXEL_SATD_C( 4,  8,  x264_pixel_satd_4x4 )

static int sa8d_8x8( pixel *pix1, intptr_t i_pix1, pixel *pix2, intptr_t i_pix2 )
{
    sum2_t tmp[8][4];
    sum2_t a0, a1, a2, a3, a4, a5, a6, a7, b0, b1, b2, b3;
    sum2_t sum = 0;
    for( int i = 0; i < 8; i++, pix1 += i_pix1, pix2 += i_pix2 )
    {
        a0 = (sum2_t)(pix1[0] - pix2[0]);
        a1 = (sum2_t)(pix1[1] - pix2[1]);
        b0 = (a0+a1) + ((a0-a1)<<BITS_PER_SUM);
        a2 = (sum2_t)(pix1[2] - pix2[2]);
        a3 = (sum2_t)(pix1[3] - pix2[3]);
        b1 = (a2+a3) + ((a2-a3)<<BITS_PER_SUM);
        a4 = (sum2_t)(pix1[4] - pix2[4]);
        a5 = (sum2_t)(pix1[5] - pix2[5]);
        b2 = (a4+a5) + ((a4-a5)<<BITS_PER_SUM);
        a6 = (sum2_t)(pix1[6] - pix2[6]);
        a7 = (sum2_t)(pix1[7] - pix2[7]);
        b3 = (a6+a7) + ((a6-a7)<<BITS_PER_SUM);
        HADAMARD4( tmp[i][0], tmp[i][1], tmp[i][2], tmp[i][3], b0,b1,b2,b3 );
    }
    for( int i = 0; i < 4; i++ )
    {
        HADAMARD4( a0, a1, a2, a3, tmp[0][i], tmp[1][i], tmp[2][i], tmp[3][i] );
        HADAMARD4( a4, a5, a6, a7, tmp[4][i], tmp[5][i], tmp[6][i], tmp[7][i] );
        b0  = abs2(a0+a4) + abs2(a0-a4);
        b0 += abs2(a1+a5) + abs2(a1-a5);
        b0 += abs2(a2+a6) + abs2(a2-a6);
        b0 += abs2(a3+a7) + abs2(a3-a7);
        sum += (sum_t)b0 + (b0>>BITS_PER_SUM);
    }
    return sum;
}

static int x264_pixel_sa8d_8x8( pixel *pix1, intptr_t i_pix1, pixel *pix2, intptr_t i_pix2 )
{
    int sum = sa8d_8x8( pix1, i_pix1, pix2, i_pix2 );
    return (sum+2)>>2;
}

static int x264_pixel_sa8d_16x16( pixel *pix1, intptr_t i_pix1, pixel *pix2, intptr_t i_pix2 )
{
    int sum = sa8d_8x8( pix1, i_pix1, pix2, i_pix2 )
            + sa8d_8x8( pix1+8, i_pix1, pix2+8, i_pix2 )
            + sa8d_8x8( pix1+8*i_pix1, i_pix1, pix2+8*i_pix2, i_pix2 )
            + sa8d_8x8( pix1+8+8*i_pix1, i_pix1, pix2+8+8*i_pix2, i_pix2 );
    return (sum+2)>>2;
}

static uint64_t pixel_hadamard_ac( pixel *pix, intptr_t stride )
{
    sum2_t tmp[32];
    sum2_t a0, a1, a2, a3, dc;
    sum2_t sum4 = 0, sum8 = 0;
    for( int i = 0; i < 8; i++, pix+=stride )
    {
        sum2_t *t = tmp + (i&3) + (i&4)*4;
        a0 = (pix[0]+pix[1]) + ((sum2_t)(pix[0]-pix[1])<<BITS_PER_SUM);
        a1 = (pix[2]+pix[3]) + ((sum2_t)(pix[2]-pix[3])<<BITS_PER_SUM);
        t[0] = a0 + a1;
        t[4] = a0 - a1;
        a2 = (pix[4]+pix[5]) + ((sum2_t)(pix[4]-pix[5])<<BITS_PER_SUM);
        a3 = (pix[6]+pix[7]) + ((sum2_t)(pix[6]-pix[7])<<BITS_PER_SUM);
        t[8] = a2 + a3;
        t[12] = a2 - a3;
    }
    for( int i = 0; i < 8; i++ )
    {
        HADAMARD4( a0, a1, a2, a3, tmp[i*4+0], tmp[i*4+1], tmp[i*4+2], tmp[i*4+3] );
        tmp[i*4+0] = a0;
        tmp[i*4+1] = a1;
        tmp[i*4+2] = a2;
        tmp[i*4+3] = a3;
        sum4 += abs2(a0) + abs2(a1) + abs2(a2) + abs2(a3);
    }
    for( int i = 0; i < 8; i++ )
    {
        HADAMARD4( a0,a1,a2,a3, tmp[i], tmp[8+i], tmp[16+i], tmp[24+i] );
        sum8 += abs2(a0) + abs2(a1) + abs2(a2) + abs2(a3);
    }
    dc = (sum_t)(tmp[0] + tmp[8] + tmp[16] + tmp[24]);
    sum4 = (sum_t)sum4 + (sum4>>BITS_PER_SUM) - dc;
    sum8 = (sum_t)sum8 + (sum8>>BITS_PER_SUM) - dc;
    return ((uint64_t)sum8<<32) + sum4;
}

#define HADAMARD_AC(w,h) \
static uint64_t x264_pixel_hadamard_ac_##w##x##h( pixel *pix, intptr_t stride )\
{\
    uint64_t sum = pixel_hadamard_ac( pix, stride );\
    if( w==16 )\
        sum += pixel_hadamard_ac( pix+8, stride );\
    if( h==16 )\
        sum += pixel_hadamard_ac( pix+8*stride, stride );\
    if( w==16 && h==16 )\
        sum += pixel_hadamard_ac( pix+8*stride+8, stride );\
    return ((sum>>34)<<32) + ((uint32_t)sum>>1);\
}
HADAMARD_AC( 16, 16 )
HADAMARD_AC( 16, 8 )
HADAMARD_AC( 8, 16 )
HADAMARD_AC( 8, 8 )

#define SAD_X( size ) \
static void x264_pixel_sad_x3_##size( pixel *fenc, pixel *pix0, pixel *pix1, pixel *pix2,\
                                      intptr_t i_stride, int scores[3] )\
{\
    scores[0] = x264_pixel_sad_##size( fenc, FENC_STRIDE, pix0, i_stride );\
    scores[1] = x264_pixel_sad_##size( fenc, FENC_STRIDE, pix1, i_stride );\
    scores[2] = x264_pixel_sad_##size( fenc, FENC_STRIDE, pix2, i_stride );\
}\
static void x264_pixel_sad_x4_##size( pixel *fenc, pixel *pix0, pixel *pix1,pixel *pix2, pixel *pix3,\
                                      intptr_t i_stride, int scores[4] )\
{\
    scores[0] = x264_pixel_sad_##size( fenc, FENC_STRIDE, pix0, i_stride );\
    scores[1] = x264_pixel_sad_##size( fenc, FENC_STRIDE, pix1, i_stride );\
    scores[2] = x264_pixel_sad_##size( fenc, FENC_STRIDE, pix2, i_stride );\
    scores[3] = x264_pixel_sad_##size( fenc, FENC_STRIDE, pix3, i_stride );\
}
SAD_X( 16x16 )
SAD_X( 16x8 )
SAD_X( 8x16 )
SAD_X( 8x8 )
SAD_X( 8x4 )
SAD_X( 4x8 )
SAD_X( 4x4 )

#define SATD_X( size, cpu ) \
static void x264_pixel_satd_x3_##size##cpu( pixel *fenc, pixel *pix0, pixel *pix1, pixel *pix2,\
                                            intptr_t i_stride, int scores[3] )\
{\
    scores[0] = x264_pixel_satd_##size##cpu( fenc, FENC_STRIDE, pix0, i_stride );\
    scores[1] = x264_pixel_satd_##size##cpu( fenc, FENC_STRIDE, pix1, i_stride );\
    scores[2] = x264_pixel_satd_##size##cpu( fenc, FENC_STRIDE, pix2, i_stride );\
}\
static void x264_pixel_satd_x4_##size##cpu( pixel *fenc, pixel *pix0, pixel *pix1, pixel *pix2, pixel *pix3,\
                                            intptr_t i_stride, int scores[4] )\
{\
    scores[0] = x264_pixel_satd_##size##cpu( fenc, FENC_STRIDE, pix0, i_stride );\
    scores[1] = x264_pixel_satd_##size##cpu( fenc, FENC_STRIDE, pix1, i_stride );\
    scores[2] = x264_pixel_satd_##size##cpu( fenc, FENC_STRIDE, pix2, i_stride );\
    scores[3] = x264_pixel_satd_##size##cpu( fenc, FENC_STRIDE, pix3, i_stride );\
}
#define SATD_X_DECL6( cpu )\
SATD_X( 16x16, cpu )\
SATD_X( 16x8, cpu )\
SATD_X( 8x16, cpu )\
SATD_X( 8x8, cpu )\
SATD_X( 8x4, cpu )\
SATD_X( 4x8, cpu )
#define SATD_X_DECL7( cpu )\
SATD_X_DECL6( cpu )\
SATD_X( 4x4, cpu )
SATD_X_DECL7()

static void ssim_4x4x2_core( const pixel *pix1, intptr_t stride1,
                             const pixel *pix2, intptr_t stride2,
                             int sums[2][4] )
{
    for( int z = 0; z < 2; z++ )
    {
        uint32_t s1 = 0, s2 = 0, ss = 0, s12 = 0;
        for( int y = 0; y < 4; y++ )
            for( int x = 0; x < 4; x++ )
            {
                int a = pix1[x+y*stride1];
                int b = pix2[x+y*stride2];
                s1  += a;
                s2  += b;
                ss  += a*a;
                ss  += b*b;
                s12 += a*b;
            }
        sums[z][0] = s1;
        sums[z][1] = s2;
        sums[z][2] = ss;
        sums[z][3] = s12;
        pix1 += 4;
        pix2 += 4;
    }
}

static float ssim_end1( int s1, int s2, int ss, int s12 )
{
#define type int
    static const int ssim_c1 = (int)(.01*.01*PIXEL_MAX*PIXEL_MAX*64 + .5);
    static const int ssim_c2 = (int)(.03*.03*PIXEL_MAX*PIXEL_MAX*64*63 + .5);
    type fs1 = s1;
    type fs2 = s2;
    type fss = ss;
    type fs12 = s12;
    type vars = fss*64 - fs1*fs1 - fs2*fs2;
    type covar = fs12*64 - fs1*fs2;
    return (float)(2*fs1*fs2 + ssim_c1) * (float)(2*covar + ssim_c2)
         / ((float)(fs1*fs1 + fs2*fs2 + ssim_c1) * (float)(vars + ssim_c2));
#undef type
}

static float ssim_end4( int sum0[5][4], int sum1[5][4], int width )
{
    float ssim = 0.0;
    for( int i = 0; i < width; i++ )
        ssim += ssim_end1( sum0[i][0] + sum0[i+1][0] + sum1[i][0] + sum1[i+1][0],
                           sum0[i][1] + sum0[i+1][1] + sum1[i][1] + sum1[i+1][1],
                           sum0[i][2] + sum0[i+1][2] + sum1[i][2] + sum1[i+1][2],
                           sum0[i][3] + sum0[i+1][3] + sum1[i][3] + sum1[i+1][3] );
    return ssim;
}

float x264_pixel_ssim_wxh( x264_pixel_function_t *pf,
                           pixel *pix1, intptr_t stride1,
                           pixel *pix2, intptr_t stride2,
                           int width, int height, void *buf, int *cnt )
{
    int z = 0;
    float ssim = 0.0;
    int (*sum0)[4] = (int(*)[4])buf;
    int (*sum1)[4] = sum0 + (width >> 2) + 3;
    width >>= 2;
    height >>= 2;
    for( int y = 1; y < height; y++ )
    {
        for( ; z <= y; z++ )
        {
            std::swap(sum0, sum1);
            for( int x = 0; x < width; x+=2 )
                pf->ssim_4x4x2_core( &pix1[4*(x+z*stride1)], stride1, &pix2[4*(x+z*stride2)], stride2, &sum0[x] );
        }
        for( int x = 0; x < width-1; x += 4 )
            ssim += pf->ssim_end4( sum0+x, sum1+x, X264_MIN(4,width-x-1) );
    }
    *cnt = (height-1) * (width-1);
    return ssim;
}

static int pixel_vsad( pixel *src, intptr_t stride, int height )
{
    int score = 0;
    for( int i = 1; i < height; i++, src += stride )
        for( int j = 0; j < 16; j++ )
            score += abs(src[j] - src[j+stride]);
    return score;
}

static int pixel_asd8( pixel *pix1, intptr_t stride1, pixel *pix2, intptr_t stride2, int height )
{
    int sum = 0;
    for( int y = 0; y < height; y++, pix1 += stride1, pix2 += stride2 )
        for( int x = 0; x < 8; x++ )
            sum += pix1[x] - pix2[x];
    return abs( sum );
}

static int x264_pixel_ads4( int enc_dc[4], uint16_t *sums, int delta,
                            uint16_t *cost_mvx, int16_t *mvs, int width, int thresh )
{
    int nmv = 0;
    for( int i = 0; i < width; i++, sums++ )
    {
        int ads = abs( enc_dc[0] - sums[0] )
                + abs( enc_dc[1] - sums[8] )
                + abs( enc_dc[2] - sums[delta] )
                + abs( enc_dc[3] - sums[delta+8] )
                + cost_mvx[i];
        if( ads < thresh )
            mvs[nmv++] = i;
    }
    return nmv;
}

static int x264_pixel_ads2( int enc_dc[2], uint16_t *sums, int delta,
                            uint16_t *cost_mvx, int16_t *mvs, int width, int thresh )
{
    int nmv = 0;
    for( int i = 0; i < width; i++, sums++ )
    {
        int ads = abs( enc_dc[0] - sums[0] )
                + abs( enc_dc[1] - sums[delta] )
                + cost_mvx[i];
        if( ads < thresh )
            mvs[nmv++] = i;
    }
    return nmv;
}

static int x264_pixel_ads1( int enc_dc[1], uint16_t *sums, int delta,
                            uint16_t *cost_mvx, int16_t *mvs, int width, int thresh )
{
    int nmv = 0;
    for( int i = 0; i<width; i++, sums++ )
    {
        int ads = abs( enc_dc[0] - sums[0] )
                + cost_mvx[i];
        if( ads < thresh )
            mvs[nmv++] = i;
    }
    return nmv;
}
// ======================= end verbatim C references =======================

// ---- driver scaffolding ----
static const uint32_t SENT = 0xDEADBEEFu;
static std::map<std::string, std::pair<long,long>> g_stats; // name -> (pass,total)
static void record(const std::string& name, bool ok) {
    auto& p = g_stats[name];
    p.second++;
    if (ok) p.first++;
    else std::cerr << "MISMATCH: " << name << "\n";
}

struct Block {
    int w = 0, h = 0, stride = 0;
    std::vector<uint8_t> px; // stride*h, padding filled with 0xAB
};
static uint8_t genVal(int kind, int x, int y, std::mt19937& rng) {
    switch (kind) {
        case 1: return 0;
        case 2: return 255;
        case 3: return ((x == 0 && y == 0) || (x == 3 && y == 5)) ? 255 : 0; // impulses
        case 4: return ((x + y) & 1) ? 255 : 0;                              // checkerboard
        case 6: return uint8_t((x * 17 + y * 29) & 255);                    // gradient
        default: return uint8_t(rng() & 255);                               // 0,5: random
    }
}
static Block makeBlock(int w, int h, int stride, int kind, std::mt19937& rng) {
    Block b; b.w = w; b.h = h; b.stride = stride;
    b.px.assign(size_t(stride) * h, 0xAB);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) b.px[y * stride + x] = genVal(kind, x, y, rng);
    return b;
}
static std::vector<uint32_t> pack(const Block& b) {
    std::vector<uint32_t> v(b.px.begin(), b.px.end());
    return v;
}
static uint32_t fbits(float f) { uint32_t u; std::memcpy(&u, &f, 4); return u; }

int main(int argc, char** argv) {
    if (argc != 2) { std::cerr << "usage: pixel_scores_parity <pixel_scores.spv>\n"; return 2; }
    const char* spv = argv[1];
    std::mt19937 rng(20261211u);
    byteexact::Gpu gpu;

    auto run = [&](std::vector<std::vector<uint32_t>>& bufs,
                   const std::vector<uint32_t>& push) {
        try { gpu.run(spv, bufs, push, 1); }
        catch (...) { gpu.run(spv, bufs, push, 1); } // one retry on transient GPU error
    };
    auto cmpOut = [&](const std::string& name, const std::vector<uint32_t>& got,
                      const std::vector<uint32_t>& exp) {
        bool ok = got.size() == exp.size();
        if (ok) for (size_t i = 0; i < got.size(); ++i) if (got[i] != exp[i]) {
            std::cerr << name << " word " << i << ": got 0x" << std::hex << got[i]
                      << " exp 0x" << exp[i] << std::dec << "\n"; ok = false; break;
        }
        record(name, ok);
    };

    x264_pixel_function_t pf{};
    pf.ssd[PIXEL_16x16] = x264_pixel_ssd_16x16; pf.ssd[PIXEL_16x8] = x264_pixel_ssd_16x8;
    pf.ssd[PIXEL_8x16] = x264_pixel_ssd_8x16;   pf.ssd[PIXEL_8x8] = x264_pixel_ssd_8x8;
    pf.ssd[PIXEL_8x4] = x264_pixel_ssd_8x4;     pf.ssd[PIXEL_4x16] = x264_pixel_ssd_4x16;
    pf.ssd[PIXEL_4x8] = x264_pixel_ssd_4x8;     pf.ssd[PIXEL_4x4] = x264_pixel_ssd_4x4;
    pf.ssd_nv12_core = pixel_ssd_nv12_core;
    pf.ssim_4x4x2_core = ssim_4x4x2_core;
    pf.ssim_end4 = ssim_end4;

    using CmpFn = int(*)(pixel*, intptr_t, pixel*, intptr_t);
    struct SizeInfo { const char* name; int w, h; CmpFn sad, ssd, satd; };
    const SizeInfo sizes8[] = {
        {"16x16",16,16,x264_pixel_sad_16x16,x264_pixel_ssd_16x16,x264_pixel_satd_16x16},
        {"16x8", 16, 8,x264_pixel_sad_16x8, x264_pixel_ssd_16x8, x264_pixel_satd_16x8},
        {"8x16", 8,16,x264_pixel_sad_8x16, x264_pixel_ssd_8x16, x264_pixel_satd_8x16},
        {"8x8",  8, 8,x264_pixel_sad_8x8,  x264_pixel_ssd_8x8,  x264_pixel_satd_8x8},
        {"8x4",  8, 4,x264_pixel_sad_8x4,  x264_pixel_ssd_8x4,  x264_pixel_satd_8x4},
        {"4x16", 4,16,x264_pixel_sad_4x16, x264_pixel_ssd_4x16, x264_pixel_satd_4x16},
        {"4x8",  4, 8,x264_pixel_sad_4x8,  x264_pixel_ssd_4x8,  x264_pixel_satd_4x8},
        {"4x4",  4, 4,x264_pixel_sad_4x4,  x264_pixel_ssd_4x4,  x264_pixel_satd_4x4},
    };
    const int kinds[] = {0,1,2,3,4,5,6}; // random,zero,255,impulse,checker,identical,gradient

    // ---- single sad/ssd/satd ----
    for (auto& sz : sizes8) for (int kind : kinds) {
        int pad1 = (kind % 3 == 0) ? 0 : (kind % 3 == 1 ? 4 : 16);
        int pad2 = (kind % 2 == 0) ? 0 : 8;
        Block A = makeBlock(sz.w, sz.h, sz.w + pad1, kind, rng);
        Block B = (kind == 5) ? A : makeBlock(sz.w, sz.h, sz.w + pad2, kind, rng);
        if (kind == 5) { /* B shares A's pixels but with B stride */ 
            B = A; }
        // for kind==5 make B with same content, its own stride:
        if (kind == 5) {
            B.stride = sz.w + pad2; B.px.assign(size_t(B.stride)*sz.h, 0xAB);
            for (int y = 0; y < sz.h; ++y) for (int x = 0; x < sz.w; ++x)
                B.px[y*B.stride+x] = A.px[y*A.stride+x];
        }
        std::vector<uint32_t> expOut(8, SENT);
        struct Item { const char* nm; uint32_t op; CmpFn fn; };
        const Item items[] = {
            {"sad",0,sz.sad},{"ssd",1,sz.ssd},{"satd",2,sz.satd}};
        for (auto& it : items) {
            std::vector<std::vector<uint32_t>> bufs{pack(A), pack(B), std::vector<uint32_t>(8, SENT)};
            run(bufs, {it.op, uint32_t(sz.w), uint32_t(sz.h), uint32_t(A.stride),
                       uint32_t(B.stride), 1, 0, 0, uint32_t(B.stride*sz.h)});
            std::vector<uint32_t> exp(8, SENT);
            exp[0] = uint32_t(it.fn(A.px.data(), A.stride, B.px.data(), B.stride));
            cmpOut(std::string("x264_pixel_") + it.nm + "_" + sz.name, bufs[2], exp);
        }
        (void)expOut;
    }

    // ---- sa8d 8x8 / 16x16 ----
    for (auto [nm, w, h, fn] : {std::tuple{"x264_pixel_sa8d_8x8",8,8,x264_pixel_sa8d_8x8},
                                std::tuple{"x264_pixel_sa8d_16x16",16,16,x264_pixel_sa8d_16x16}}) {
        for (int kind : kinds) {
            Block A = makeBlock(w, h, w + (kind%3)*4, kind, rng);
            Block B = makeBlock(w, h, w + (kind%2)*8, kind, rng);
            if (kind == 5) { B.stride = w + (kind%2)*8; B.px.assign(size_t(B.stride)*h,0xAB);
                for (int y=0;y<h;++y) for (int x=0;x<w;++x) B.px[y*B.stride+x]=A.px[y*A.stride+x]; }
            std::vector<std::vector<uint32_t>> bufs{pack(A), pack(B), std::vector<uint32_t>(8,SENT)};
            run(bufs, {3, uint32_t(w), uint32_t(h), uint32_t(A.stride), uint32_t(B.stride), 1,0,0,uint32_t(B.stride*h)});
            std::vector<uint32_t> exp(8,SENT);
            exp[0] = uint32_t(fn(A.px.data(), A.stride, B.px.data(), B.stride));
            cmpOut(nm, bufs[2], exp);
        }
    }

    // ---- sad_x3/x4, satd_x3/x4 (7 sizes, no 4x16) ----
    using X3Fn = void(*)(pixel*, pixel*, pixel*, pixel*, intptr_t, int*);
    using X4Fn = void(*)(pixel*, pixel*, pixel*, pixel*, pixel*, intptr_t, int*);
    struct XSize { const char* name; int w,h; X3Fn sad3; X4Fn sad4; X3Fn satd3; X4Fn satd4; };
    // NOTE z-chicken: C x3/x4 use FENC_STRIDE for fenc; driver uses stride==FENC_STRIDE for A.
    const XSize xsizes[] = {
        {"16x16",16,16,x264_pixel_sad_x3_16x16,x264_pixel_sad_x4_16x16,x264_pixel_satd_x3_16x16,x264_pixel_satd_x4_16x16},
        {"16x8", 16, 8,x264_pixel_sad_x3_16x8, x264_pixel_sad_x4_16x8, x264_pixel_satd_x3_16x8, x264_pixel_satd_x4_16x8},
        {"8x16", 8,16,x264_pixel_sad_x3_8x16,x264_pixel_sad_x4_8x16,x264_pixel_satd_x3_8x16,x264_pixel_satd_x4_8x16},
        {"8x8",  8, 8,x264_pixel_sad_x3_8x8,  x264_pixel_sad_x4_8x8,  x264_pixel_satd_x3_8x8,  x264_pixel_satd_x4_8x8},
        {"8x4",  8, 4,x264_pixel_sad_x3_8x4,  x264_pixel_sad_x4_8x4,  x264_pixel_satd_x3_8x4,  x264_pixel_satd_x4_8x4},
        {"4x8",  4, 8,x264_pixel_sad_x3_4x8,  x264_pixel_sad_x4_4x8,  x264_pixel_satd_x3_4x8,  x264_pixel_satd_x4_4x8},
        {"4x4",  4, 4,x264_pixel_sad_x3_4x4,  x264_pixel_sad_x4_4x4,  x264_pixel_satd_x3_4x4,  x264_pixel_satd_x4_4x4},
    };
    for (auto& sz : xsizes) for (int kind : kinds) {
        Block A = makeBlock(sz.w, sz.h, FENC_STRIDE, kind, rng);
        int cs = sz.w + ((kind % 3) ? 4 : 0);
        Block C0 = makeBlock(sz.w, sz.h, cs, kind, rng);
        Block C1 = makeBlock(sz.w, sz.h, cs, kind, rng);
        Block C2 = makeBlock(sz.w, sz.h, cs, kind, rng);
        Block C3 = makeBlock(sz.w, sz.h, cs, kind, rng);
        if (kind == 5) { // all candidates identical to A content
            for (Block* bp : {&C0,&C1,&C2,&C3}) {
                bp->stride = cs; bp->px.assign(size_t(cs)*sz.h, 0xAB);
                for (int y=0;y<sz.h;++y) for (int x=0;x<sz.w;++x) bp->px[y*cs+x]=A.px[y*FENC_STRIDE+x];
            }
        }
        std::vector<uint32_t> buf1;
        for (auto* bp : {&C0,&C1,&C2,&C3}) { auto p = pack(*bp); buf1.insert(buf1.end(), p.begin(), p.end()); }
        uint32_t plane = uint32_t(cs * sz.h);
        struct XItem { const char* nm; uint32_t op; uint32_t count; X3Fn f3; X4Fn f4; };
        const XItem xitems[] = {
            {"sad",4,3,sz.sad3,sz.sad4},{"sad",4,4,sz.sad3,sz.sad4},
            {"satd",5,3,sz.satd3,sz.satd4},{"satd",5,4,sz.satd3,sz.satd4}};
        for (auto& it : xitems) {
            std::vector<std::vector<uint32_t>> bufs{pack(A), buf1, std::vector<uint32_t>(8,SENT)};
            run(bufs, {it.op, uint32_t(sz.w), uint32_t(sz.h), uint32_t(A.stride),
                       uint32_t(cs), it.count, 0, 0, plane});
            int scores[4]; scores[0]=scores[1]=scores[2]=scores[3]=int32_t(SENT);
            Block* cps[4] = {&C0,&C1,&C2,&C3};
            if (it.count == 3)
                it.f3(A.px.data(), cps[0]->px.data(), cps[1]->px.data(), cps[2]->px.data(), cs, scores);
            else
                it.f4(A.px.data(), cps[0]->px.data(), cps[1]->px.data(), cps[2]->px.data(), cps[3]->px.data(), cs, scores);
            std::vector<uint32_t> exp(8,SENT);
            for (int i = 0; i < 4; ++i) exp[i] = uint32_t(scores[i]);
            cmpOut(std::string("x264_pixel_") + it.nm + "_x" + std::to_string(it.count) + "_" + sz.name,
                   bufs[2], exp);
        }
    }

    // ---- hadamard_ac ----
    {
        using Fn = uint64_t(*)(pixel*, intptr_t);
        struct HI { const char* nm; int w,h; Fn fn; };
        const HI his[] = {
            {"x264_pixel_hadamard_ac_16x16",16,16,x264_pixel_hadamard_ac_16x16},
            {"x264_pixel_hadamard_ac_16x8",16,8,x264_pixel_hadamard_ac_16x8},
            {"x264_pixel_hadamard_ac_8x16",8,16,x264_pixel_hadamard_ac_8x16},
            {"x264_pixel_hadamard_ac_8x8",8,8,x264_pixel_hadamard_ac_8x8}};
        for (auto& it : his) for (int kind : kinds) {
            Block A = makeBlock(it.w, it.h, it.w + (kind%3)*4, kind, rng);
            std::vector<std::vector<uint32_t>> bufs{pack(A), {0}, std::vector<uint32_t>(8,SENT)};
            run(bufs, {6, uint32_t(it.w), uint32_t(it.h), uint32_t(A.stride), 0, 1,0,0,0});
            uint64_t v = it.fn(A.px.data(), A.stride);
            std::vector<uint32_t> exp(8,SENT); exp[0]=uint32_t(v); exp[1]=uint32_t(v>>32);
            cmpOut(it.nm, bufs[2], exp);
        }
    }

    // ---- pixel_var ----
    {
        using Fn = uint64_t(*)(pixel*, intptr_t);
        struct VI { const char* nm; int w,h; Fn fn; };
        const VI vis[] = {
            {"pixel_var_16x16",16,16,pixel_var_16x16},
            {"pixel_var_8x16",8,16,pixel_var_8x16},
            {"pixel_var_8x8",8,8,pixel_var_8x8}};
        for (auto& it : vis) for (int kind : kinds) {
            Block A = makeBlock(it.w, it.h, it.w + (kind%3)*4, kind, rng);
            std::vector<std::vector<uint32_t>> bufs{pack(A), {0}, std::vector<uint32_t>(8,SENT)};
            run(bufs, {7, uint32_t(it.w), uint32_t(it.h), uint32_t(A.stride), 0, 1,0,0,0});
            uint64_t v = it.fn(A.px.data(), A.stride);
            std::vector<uint32_t> exp(8,SENT); exp[0]=uint32_t(v); exp[1]=uint32_t(v>>32);
            cmpOut(it.nm, bufs[2], exp);
        }
    }

    // ---- pixel_var2 ----
    {
        struct VI { const char* nm; int h, shift; int(*fn)(pixel*,pixel*,int*); };
        const VI vis[] = {
            {"pixel_var2_8x16",16,7,pixel_var2_8x16},
            {"pixel_var2_8x8",8,6,pixel_var2_8x8}};
        for (auto& it : vis) for (int kind : kinds) {
            std::vector<uint8_t> fenc(size_t(FENC_STRIDE)*it.h, 0xAB), fdec(size_t(FDEC_STRIDE)*it.h, 0xAB);
            for (int y = 0; y < it.h; ++y) for (int x = 0; x < 8; ++x) {
                fenc[y*FENC_STRIDE+x] = genVal(kind,x,y,rng);
                fenc[y*FENC_STRIDE+x+FENC_STRIDE/2] = genVal(kind,x+8,y,rng);
                fdec[y*FDEC_STRIDE+x] = (kind==5) ? fenc[y*FENC_STRIDE+x]
                                                  : genVal(kind,x,y,rng);
                fdec[y*FDEC_STRIDE+x+FDEC_STRIDE/2] = (kind==5) ? fenc[y*FENC_STRIDE+x+FENC_STRIDE/2]
                                                  : genVal(kind,x+8,y,rng);
            }
            std::vector<std::vector<uint32_t>> bufs{
                std::vector<uint32_t>(fenc.begin(),fenc.end()),
                std::vector<uint32_t>(fdec.begin(),fdec.end()),
                std::vector<uint32_t>(8,SENT)};
            run(bufs, {8, 8, uint32_t(it.h), FENC_STRIDE, FDEC_STRIDE, 1, 0, uint32_t(it.shift), 0});
            int ssd[2] = {int32_t(SENT), int32_t(SENT)};
            int r = it.fn(fenc.data(), fdec.data(), ssd);
            std::vector<uint32_t> exp(8,SENT);
            exp[0]=uint32_t(r); exp[1]=uint32_t(ssd[0]); exp[2]=uint32_t(ssd[1]);
            cmpOut(it.nm, bufs[2], exp);
        }
    }

    // ---- x264_pixel_ssd_wxh ----
    {
        const int dims[][2] = {{16,16},{32,16},{20,20},{24,24},{13,11},{7,7},{18,10},{8,8},{40,9},{1,1}};
        for (auto& d : dims) for (int kind : kinds) {
            int w=d[0], h=d[1];
            Block A = makeBlock(w,h,w+(kind%2)*8,kind,rng);
            Block B = makeBlock(w,h,w+(kind%3)*4,kind,rng);
            if (kind==5){ B.stride=w+(kind%3)*4; B.px.assign(size_t(B.stride)*h,0xAB);
                for(int y=0;y<h;++y)for(int x=0;x<w;++x)B.px[y*B.stride+x]=A.px[y*A.stride+x]; }
            std::vector<std::vector<uint32_t>> bufs{pack(A),pack(B),std::vector<uint32_t>(8,SENT)};
            run(bufs,{9,uint32_t(w),uint32_t(h),uint32_t(A.stride),uint32_t(B.stride),1,0,0,0});
            uint64_t v = x264_pixel_ssd_wxh(&pf, A.px.data(), A.stride, B.px.data(), B.stride, w, h);
            std::vector<uint32_t> exp(8,SENT); exp[0]=uint32_t(v); exp[1]=uint32_t(v>>32);
            cmpOut("x264_pixel_ssd_wxh", bufs[2], exp);
        }
    }

    // ---- ssd_nv12_core / ssd_nv12 ----
    {
        const int dims[][2] = {{16,16},{24,12},{18,10},{8,8},{20,6}};
        for (auto& d : dims) for (int kind : kinds) {
            int w=d[0], h=d[1]; // interleaved UV: stored width = 2*w stored as block width 2*w
            Block A = makeBlock(2*w,h,2*w+(kind%2)*8,kind,rng);
            Block B = makeBlock(2*w,h,2*w+(kind%3)*4,kind,rng);
            if (kind==5){ B.stride=2*w+(kind%3)*4; B.px.assign(size_t(B.stride)*h,0xAB);
                for(int y=0;y<h;++y)for(int x=0;x<2*w;++x)B.px[y*B.stride+x]=A.px[y*A.stride+x]; }
            for (uint32_t op : {10u,11u}) {
                std::vector<std::vector<uint32_t>> bufs{pack(A),pack(B),std::vector<uint32_t>(8,SENT)};
                run(bufs,{op,uint32_t(w),uint32_t(h),uint32_t(A.stride),uint32_t(B.stride),1,0,0,0});
                uint64_t su=0, sv=0;
                if (op==10) pixel_ssd_nv12_core(A.px.data(),A.stride,B.px.data(),B.stride,w,h,&su,&sv);
                else x264_pixel_ssd_nv12(&pf,A.px.data(),A.stride,B.px.data(),B.stride,w,h,&su,&sv);
                std::vector<uint32_t> exp(8,SENT);
                exp[0]=uint32_t(su); exp[1]=uint32_t(su>>32); exp[2]=uint32_t(sv); exp[3]=uint32_t(sv>>32);
                cmpOut(op==10?"pixel_ssd_nv12_core":"x264_pixel_ssd_nv12", bufs[2], exp);
            }
        }
    }

    // ---- pixel_vsad / pixel_asd8 ----
    for (int kind : kinds) for (int h : {16,32,2}) {
        Block A = makeBlock(16,h,16+(kind%2)*8,kind,rng);
        std::vector<std::vector<uint32_t>> bufs{pack(A),{0},std::vector<uint32_t>(8,SENT)};
        run(bufs,{12,16,uint32_t(h),uint32_t(A.stride),0,1,0,0,0});
        std::vector<uint32_t> exp(8,SENT); exp[0]=uint32_t(pixel_vsad(A.px.data(),A.stride,h));
        cmpOut("pixel_vsad", bufs[2], exp);
    }
    for (int kind : kinds) for (int h : {1,8,16,32}) {
        Block A = makeBlock(8,h,8+(kind%2)*8,kind,rng);
        Block B = makeBlock(8,h,8+(kind%3)*4,kind,rng);
        if (kind==5){ B.stride=8+(kind%3)*4; B.px.assign(size_t(B.stride)*h,0xAB);
            for(int y=0;y<h;++y)for(int x=0;x<8;++x)B.px[y*B.stride+x]=A.px[y*A.stride+x]; }
        std::vector<std::vector<uint32_t>> bufs{pack(A),pack(B),std::vector<uint32_t>(8,SENT)};
        run(bufs,{13,8,uint32_t(h),uint32_t(A.stride),uint32_t(B.stride),1,0,0,uint32_t(B.stride*h)});
        std::vector<uint32_t> exp(8,SENT);
        exp[0]=uint32_t(pixel_asd8(A.px.data(),A.stride,B.px.data(),B.stride,h));
        cmpOut("pixel_asd8", bufs[2], exp);
    }

    // ---- ads1/ads2/ads4 ----
    {
        const int width = 48;
        const int threshVals[] = {0, 1000, 5000, INT32_MAX};
        for (int variant = 0; variant < 4; ++variant) for (int kind : kinds) {
            int delta = width;
            int thresh = threshVals[variant];
            int encdc[4]; for (int i=0;i<4;++i) encdc[i]=int(rng()%8192);
            int nsums = delta + width + 8;
            std::vector<uint16_t> sums(nsums), cost(width);
            for (auto& s : sums) s = uint16_t(rng()%8192);
            for (auto& c : cost) c = uint16_t(rng()%2000);
            if (kind == 3) { // impulse-like: all sums match enc_dc, cost = thresh-1/thresh/thresh+1 edges
                for (int i=0;i<width;++i){
                    sums[i]=uint16_t(encdc[0]); sums[i+8]=uint16_t(encdc[1]);
                    sums[i+delta]=uint16_t(encdc[2]); sums[i+delta+8]=uint16_t(encdc[3]);
                }
                thresh = 1234;
                for (int i=0;i<width;++i) cost[i]= (i%3==0)? uint16_t(1234) : (i%3==1)? uint16_t(1233) : uint16_t(1235);
            }
            std::vector<uint32_t> b0(4), b1(nsums), b2(width);
            for (int i=0;i<4;++i) b0[i]=uint32_t(encdc[i]);
            for (int i=0;i<nsums;++i) b1[i]=sums[i];
            for (int i=0;i<width;++i) b2[i]=cost[i];
            struct AI { const char* nm; uint32_t op; int blocks; };
            const AI ais[] = {{"x264_pixel_ads1",14,1},{"x264_pixel_ads2",15,2},{"x264_pixel_ads4",16,4}};
            for (auto& it : ais) {
                std::vector<std::vector<uint32_t>> bufs{b0,b1,b2,{SENT},std::vector<uint32_t>(width+2,SENT)};
                run(bufs,{it.op,uint32_t(width),0,0,0,1,uint32_t(delta),uint32_t(thresh),0});
                int16_t mvs[64]; for (int i=0;i<64;++i) mvs[i]=int16_t(-7);
                int nmv = it.blocks==4 ? x264_pixel_ads4(encdc, sums.data(), delta, cost.data(), mvs, width, thresh)
                        : it.blocks==2 ? x264_pixel_ads2(encdc, sums.data(), delta, cost.data(), mvs, width, thresh)
                        : x264_pixel_ads1(encdc, sums.data(), delta, cost.data(), mvs, width, thresh);
                std::vector<uint32_t> exp(width+2,SENT);
                exp[0]=uint32_t(nmv);
                for (int i=0;i<nmv;++i) exp[1+i]=uint32_t(uint16_t(mvs[i]));
                cmpOut(it.nm, bufs[4], exp);
            }
        }
    }

    // ---- ssim_4x4x2_core ----
    for (int kind : kinds) {
        Block A = makeBlock(8,4,8+(kind%2)*8,kind,rng);
        Block B = makeBlock(8,4,8+(kind%3)*4,kind,rng);
        if (kind==5){ B.stride=8+(kind%3)*4; B.px.assign(size_t(B.stride)*4,0xAB);
            for(int y=0;y<4;++y)for(int x=0;x<8;++x)B.px[y*B.stride+x]=A.px[y*A.stride+x]; }
        std::vector<std::vector<uint32_t>> bufs{pack(A),pack(B),std::vector<uint32_t>(16,SENT)};
        run(bufs,{17,8,4,uint32_t(A.stride),uint32_t(B.stride),1,0,0,0});
        int sums[2][4]; ssim_4x4x2_core(A.px.data(),A.stride,B.px.data(),B.stride,sums);
        std::vector<uint32_t> exp(16,SENT);
        for (int z=0;z<2;++z) for (int k=0;k<4;++k) exp[z*4+k]=uint32_t(sums[z][k]);
        cmpOut("ssim_4x4x2_core", bufs[2], exp);
    }

    // ---- ssim_end4 ----
    for (int kind : kinds) for (int wdt : {1,2,3,4}) {
        int sum0[5][4], sum1[5][4];
        // realistic ssim_4x4x2_core sum ranges: s1/s2 <= 16*255, ss/s12 <= 16*255*255
        for (int i=0;i<5;++i) for (int k=0;k<4;++k) {
            sum0[i][k] = int(rng() % (k==2||k==3 ? 1040401u : 4081u));
            sum1[i][k] = int(rng() % (k==2||k==3 ? 1040401u : 4081u));
        }
        if (kind==1) std::memset(sum0,0,sizeof(sum0)), std::memset(sum1,0,sizeof(sum1));
        std::vector<uint32_t> b0(20), b1(20);
        for (int i=0;i<5;++i) for (int k=0;k<4;++k){ b0[i*4+k]=uint32_t(sum0[i][k]); b1[i*4+k]=uint32_t(sum1[i][k]); }
        std::vector<std::vector<uint32_t>> bufs{b0,b1,std::vector<uint32_t>(8,SENT)};
        run(bufs,{18,uint32_t(wdt),0,0,0,1,0,0,0});
        std::vector<uint32_t> exp(8,SENT); exp[0]=fbits(ssim_end4(sum0,sum1,wdt));
        cmpOut("ssim_end4", bufs[2], exp);
    }

    // ---- x264_pixel_ssim_wxh ----
    {
        const int dims[][2] = {{8,8},{16,16},{32,16},{16,32},{20,12},{12,20},{24,24}};
        static int buf[512][4];
        for (auto& d : dims) for (int kind : kinds) {
            int w=d[0], h=d[1];
            Block A = makeBlock(w,h,w+(kind%2)*8,kind,rng);
            Block B = makeBlock(w,h,w+(kind%3)*4,kind,rng);
            if (kind==5){ B.stride=w+(kind%3)*4; B.px.assign(size_t(B.stride)*h,0xAB);
                for(int y=0;y<h;++y)for(int x=0;x<w;++x)B.px[y*B.stride+x]=A.px[y*A.stride+x]; }
            std::vector<std::vector<uint32_t>> bufs{pack(A),pack(B),std::vector<uint32_t>(8,SENT)};
            run(bufs,{19,uint32_t(w),uint32_t(h),uint32_t(A.stride),uint32_t(B.stride),1,0,0,0});
            int cnt = -1;
            float v = x264_pixel_ssim_wxh(&pf, A.px.data(), A.stride, B.px.data(), B.stride, w, h, buf, &cnt);
            std::vector<uint32_t> exp(8,SENT); exp[0]=fbits(v); exp[1]=uint32_t(cnt);
            cmpOut("x264_pixel_ssim_wxh", bufs[2], exp);
        }
    }

    long totalPass = 0, totalCases = 0;
    for (auto& [name, p] : g_stats) {
        std::cout << name << ": " << p.first << "/" << p.second << "\n";
        totalPass += p.first; totalCases += p.second;
    }
    std::cout << "TOTAL: " << totalPass << "/" << totalCases << " cases passed\n";
    return totalPass == totalCases && totalCases > 0 ? 0 : 1;
}
