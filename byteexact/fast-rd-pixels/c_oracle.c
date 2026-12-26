#include "c_oracle.h"

#include <math.h>
#include <stdlib.h>

/*
 * Independent C11 scalar oracle for the 8-bit paths used by the integration
 * harness.  The SATD body is the scalar common/pixel.c packed-lane algorithm;
 * it is kept here as C so the C++ translation is checked side by side.
 */
typedef uint8_t pixel;
typedef uint16_t sum_t;
typedef uint32_t sum2_t;
#define BITS_PER_SUM 16

#define HADAMARD4(d0, d1, d2, d3, s0, s1, s2, s3) { \
    sum2_t t0 = s0 + s1; \
    sum2_t t1 = s0 - s1; \
    sum2_t t2 = s2 + s3; \
    sum2_t t3 = s2 - s3; \
    d0 = t0 + t2; \
    d2 = t0 - t2; \
    d1 = t1 + t3; \
    d3 = t1 - t3; \
}

static sum2_t oracle_abs2(sum2_t a)
{
    sum2_t s = ((a >> (BITS_PER_SUM - 1)) &
                (((sum2_t)1 << BITS_PER_SUM) + 1)) * ((sum_t)-1);
    return (a + s) ^ s;
}

int fast_rd_pixels_c_sad16(const uint8_t* source, int source_stride,
                           const uint8_t* prediction, int prediction_stride)
{
    const pixel* pix1 = source;
    const pixel* pix2 = prediction;
    int sum = 0;
    for (int y = 0; y < 16; ++y) {
        for (int x = 0; x < 16; ++x)
            sum += abs((int)pix1[x] - (int)pix2[x]);
        pix1 += source_stride;
        pix2 += prediction_stride;
    }
    return sum;
}

static int oracle_satd_8x4(const pixel* pix1, intptr_t i_pix1,
                           const pixel* pix2, intptr_t i_pix2)
{
    sum2_t tmp[4][4];
    sum2_t a0, a1, a2, a3;
    sum2_t sum = 0;
    for (int i = 0; i < 4; ++i, pix1 += i_pix1, pix2 += i_pix2) {
        a0 = (sum2_t)(pix1[0] - pix2[0]) +
             ((sum2_t)(pix1[4] - pix2[4]) << BITS_PER_SUM);
        a1 = (sum2_t)(pix1[1] - pix2[1]) +
             ((sum2_t)(pix1[5] - pix2[5]) << BITS_PER_SUM);
        a2 = (sum2_t)(pix1[2] - pix2[2]) +
             ((sum2_t)(pix1[6] - pix2[6]) << BITS_PER_SUM);
        a3 = (sum2_t)(pix1[3] - pix2[3]) +
             ((sum2_t)(pix1[7] - pix2[7]) << BITS_PER_SUM);
        HADAMARD4(tmp[i][0], tmp[i][1], tmp[i][2], tmp[i][3], a0, a1, a2, a3);
    }
    for (int i = 0; i < 4; ++i) {
        HADAMARD4(a0, a1, a2, a3,
                  tmp[0][i], tmp[1][i], tmp[2][i], tmp[3][i]);
        sum += oracle_abs2(a0) + oracle_abs2(a1) +
               oracle_abs2(a2) + oracle_abs2(a3);
    }
    return (((sum_t)sum) + (sum >> BITS_PER_SUM)) >> 1;
}

int fast_rd_pixels_c_satd16(const uint8_t* source, int source_stride,
                            const uint8_t* prediction, int prediction_stride)
{
    const pixel* pix1 = source;
    const pixel* pix2 = prediction;
    const intptr_t s1 = source_stride;
    const intptr_t s2 = prediction_stride;
    int sum = oracle_satd_8x4(pix1, s1, pix2, s2);
    sum += oracle_satd_8x4(pix1 + 4 * s1, s1, pix2 + 4 * s2, s2);
    sum += oracle_satd_8x4(pix1 + 8, s1, pix2 + 8, s2);
    sum += oracle_satd_8x4(pix1 + 8 + 4 * s1, s1,
                           pix2 + 8 + 4 * s2, s2);
    sum += oracle_satd_8x4(pix1 + 8 * s1, s1, pix2 + 8 * s2, s2);
    sum += oracle_satd_8x4(pix1 + 12 * s1, s1, pix2 + 12 * s2, s2);
    sum += oracle_satd_8x4(pix1 + 8 + 8 * s1, s1,
                           pix2 + 8 + 8 * s2, s2);
    sum += oracle_satd_8x4(pix1 + 8 + 12 * s1, s1,
                           pix2 + 8 + 12 * s2, s2);
    return sum;
}

/* x264_lambda_tab[0..51], copied from common/tables.c for this 8-bit profile. */
static const uint16_t oracle_lambda_tab[52] = {
     1,  1,  1,  1,  1,  1,  1,  1,
     1,  1,  1,  1,  1,  1,  1,  1,
     2,  2,  2,  2,  3,  3,  3,  4,
     4,  4,  5,  6,  6,  7,  8,  9,
    10, 11, 13, 14, 16, 18, 20, 23,
    25, 29, 32, 36, 40, 45, 51, 57,
    64, 72, 81, 91
};

int fast_rd_pixels_c_lambda(int qp)
{
    if (qp < 0 || qp > 51)
        return -1;
    return oracle_lambda_tab[qp];
}

int fast_rd_pixels_c_mvd_component(int qp, int mvd, int mv_range)
{
    const int lambda = fast_rd_pixels_c_lambda(qp);
    const int64_t limit = 8LL * (int64_t)mv_range;
    const int64_t index = (int64_t)mvd;
    if (lambda < 0 || mv_range <= 0 || index < -limit || index > limit)
        return -1;

    const uint32_t magnitude = (uint32_t)(index < 0 ? -index : index);
    const float log_value = magnitude == 0
        ? 0.718f
        : log2f((float)(magnitude + 1)) * 2.0f + 1.718f;
    int cost = (int)((float)lambda * log_value + 0.5f);
    if (cost > 65535)
        cost = 65535;
    return cost;
}
