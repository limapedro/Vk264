#include "c_oracle.h"

#include <stddef.h>
#include <string.h>

/* Independent C scalar oracle for the pinned 8-bit profile.  It intentionally
 * shares no C++ implementation code with the producer. */

static int floor_div_c(int value, int divisor) {
    int quotient = value / divisor;
    if (value % divisor < 0)
        --quotient;
    return quotient;
}

static int mod_c(int value, int divisor) {
    int result = value % divisor;
    return result < 0 ? result + divisor : result;
}

static int ashift_c(int value, int shift) {
    if (value >= 0)
        return value >> shift;
    return -(((-value) + (1 << shift) - 1) >> shift);
}

static int clip_c(int value) {
    return value < 0 ? 0 : value > 255 ? 255 : value;
}

static int div_c(int numerator, int denominator) {
    return (numerator + (denominator >> 1)) / denominator;
}

static int shift_c(int value, int shift) {
    if (shift <= 0)
        return value << -shift;
    return (value + (1 << (shift - 1))) >> shift;
}

void rd_pixels_c_dct4x4(const OracleBlock* input, OracleBlock* output) {
    int32_t d[16];
    int32_t tmp[16] = {0};
    int i;
    memcpy(d, input->v, sizeof(d));
    for (i = 0; i < 4; ++i) {
        int s03 = d[i*4+0] + d[i*4+3];
        int s12 = d[i*4+1] + d[i*4+2];
        int d03 = d[i*4+0] - d[i*4+3];
        int d12 = d[i*4+1] - d[i*4+2];
        tmp[0*4+i] = s03 + s12;
        tmp[1*4+i] = 2*d03 + d12;
        tmp[2*4+i] = s03 - s12;
        tmp[3*4+i] = d03 - 2*d12;
    }
    for (i = 0; i < 4; ++i) {
        int s03 = tmp[i*4+0] + tmp[i*4+3];
        int s12 = tmp[i*4+1] + tmp[i*4+2];
        int d03 = tmp[i*4+0] - tmp[i*4+3];
        int d12 = tmp[i*4+1] - tmp[i*4+2];
        output->v[i*4+0] = s03 + s12;
        output->v[i*4+1] = 2*d03 + d12;
        output->v[i*4+2] = s03 - s12;
        output->v[i*4+3] = d03 - 2*d12;
    }
}

void rd_pixels_c_idct4x4(const OracleBlock* input, OracleBlock* output) {
    int32_t tmp[16] = {0};
    int32_t d[16] = {0};
    int i;
    for (i = 0; i < 4; ++i) {
        int s02 = input->v[0*4+i] + input->v[2*4+i];
        int d02 = input->v[0*4+i] - input->v[2*4+i];
        int s13 = input->v[1*4+i] + ashift_c(input->v[3*4+i], 1);
        int d13 = ashift_c(input->v[1*4+i], 1) - input->v[3*4+i];
        tmp[i*4+0] = s02 + s13;
        tmp[i*4+1] = d02 + d13;
        tmp[i*4+2] = d02 - d13;
        tmp[i*4+3] = s02 - s13;
    }
    for (i = 0; i < 4; ++i) {
        int s02 = tmp[0*4+i] + tmp[2*4+i];
        int d02 = tmp[0*4+i] - tmp[2*4+i];
        int s13 = tmp[1*4+i] + ashift_c(tmp[3*4+i], 1);
        int d13 = ashift_c(tmp[1*4+i], 1) - tmp[3*4+i];
        d[0*4+i] = ashift_c(s02 + s13 + 32, 6);
        d[1*4+i] = ashift_c(d02 + d13 + 32, 6);
        d[2*4+i] = ashift_c(d02 - d13 + 32, 6);
        d[3*4+i] = ashift_c(s02 - s13 + 32, 6);
    }
    memcpy(output->v, d, sizeof(d));
}

void rd_pixels_c_scan4(const OracleBlock* input, OracleBlock* output) {
    static const uint8_t scan[16] = {
        0, 4, 1, 2, 5, 8, 12, 9, 6, 3, 7, 10, 13, 14, 11, 15
    };
    int i;
    for (i = 0; i < 16; ++i)
        output->v[i] = input->v[scan[i]];
}

typedef struct OracleQuantTables {
    int dequant[4][6][16];
    int mf[4][52][16];
    int bias[4][52][16];
} OracleQuantTables;

static OracleQuantTables oracle_tables;
static int oracle_tables_ready = 0;

static void oracle_init_tables(void) {
    static const int ds[6][3] = {
        {10,13,16}, {11,14,18}, {13,16,20},
        {14,18,23}, {16,20,25}, {18,23,29}
    };
    static const int qs[6][3] = {
        {13107,8066,5243}, {11916,7490,4660},
        {10082,6554,4194}, {9362,5825,3647},
        {8192,5243,3355}, {7282,4559,2893}
    };
    static const int deadzone[4] = {21,11,21,11};
    int q, cat, i;
    if (oracle_tables_ready)
        return;
    memset(&oracle_tables, 0, sizeof(oracle_tables));
    for (q = 0; q < 6; ++q) {
        for (i = 0; i < 16; ++i) {
            int j = (i & 1) + ((i >> 2) & 1);
            for (cat = 0; cat < 4; ++cat)
                oracle_tables.dequant[cat][q][i] = ds[q][j] * 16;
        }
    }
    for (cat = 0; cat < 4; ++cat) {
        for (q = 0; q <= 51; ++q) {
            for (i = 0; i < 16; ++i) {
                int j = (i & 1) + ((i >> 2) & 1);
                int m = shift_c(qs[q%6][j], q/6 - 1);
                oracle_tables.mf[cat][q][i] = m;
                if (m)
                    oracle_tables.bias[cat][q][i] =
                        div_c(deadzone[cat] << 10, m) < 32768/m
                        ? div_c(deadzone[cat] << 10, m) : 32768/m;
            }
        }
    }
    oracle_tables_ready = 1;
}

int rd_pixels_c_quant4x4(OracleBlock* block, int qp, int chroma) {
    int category = chroma ? 3 : 1;
    int nonzero = 0;
    int i;
    oracle_init_tables();
    for (i = 0; i < 16; ++i) {
        int coefficient = block->v[i];
        uint32_t magnitude = coefficient > 0 ? (uint32_t)coefficient : (uint32_t)(-(int64_t)coefficient);
        uint32_t product = ((uint32_t)oracle_tables.bias[category][qp][i] + magnitude) *
                           (uint32_t)oracle_tables.mf[category][qp][i];
        int32_t quantized = (int32_t)(product >> 16);
        block->v[i] = coefficient > 0 ? quantized : -quantized;
        nonzero = nonzero || block->v[i] != 0;
    }
    return nonzero;
}

void rd_pixels_c_dequant4x4(OracleBlock* block, int qp, int chroma) {
    int category = chroma ? 3 : 1;
    int qbits = qp/6 - 4;
    int i;
    oracle_init_tables();
    for (i = 0; i < 16; ++i) {
        int product = block->v[i] * oracle_tables.dequant[category][qp%6][i];
        if (qbits >= 0)
            block->v[i] = product * (1 << qbits);
        else
            block->v[i] = ashift_c(product + (1 << (-qbits-1)), -qbits);
    }
}

int rd_pixels_c_decimate_score(const int32_t* coefficients, int count) {
    static const uint8_t table[16] = {
        3,2,2,1,1,1,0,0,0,0,0,0,0,0,0,0
    };
    int index = count - 1;
    int score = 0;
    while (index >= 0 && coefficients[index] == 0)
        --index;
    while (index >= 0) {
        uint32_t level = (uint32_t)(coefficients[index--] + 1);
        int run = 0;
        if (level > 2)
            return 9;
        while (index >= 0 && coefficients[index] == 0) {
            --index;
            ++run;
        }
        score += table[run];
    }
    return score;
}

static int ref_at_c(const uint8_t* ref, int stride, int padding, int x, int y) {
    return ref[(y + padding) * stride + (x + padding)];
}

static int h_tap_c(const uint8_t* ref, int stride, int padding, int x, int y) {
    return ref_at_c(ref,stride,padding,x-2,y) + ref_at_c(ref,stride,padding,x+3,y)
         - 5*(ref_at_c(ref,stride,padding,x-1,y)+ref_at_c(ref,stride,padding,x+2,y))
         + 20*(ref_at_c(ref,stride,padding,x,y)+ref_at_c(ref,stride,padding,x+1,y));
}

static int v_tap_c(const uint8_t* ref, int stride, int padding, int x, int y) {
    return ref_at_c(ref,stride,padding,x,y-2) + ref_at_c(ref,stride,padding,x,y+3)
         - 5*(ref_at_c(ref,stride,padding,x,y-1)+ref_at_c(ref,stride,padding,x,y+2))
         + 20*(ref_at_c(ref,stride,padding,x,y)+ref_at_c(ref,stride,padding,x,y+1));
}

static int hpel0_c[16] = {0,1,1,1,0,1,1,1,2,3,3,3,0,1,1,1};
static int hpel1_c[16] = {0,0,1,0,2,2,3,2,2,2,3,2,2,2,3,2};

static int sample_half_c(const uint8_t* ref, int stride, int padding,
                         int which, int x, int y) {
    if (which == 0)
        return ref_at_c(ref,stride,padding,x,y);
    if (which == 1)
        return clip_c(ashift_c(h_tap_c(ref,stride,padding,x,y)+16,5));
    if (which == 2)
        return clip_c(ashift_c(v_tap_c(ref,stride,padding,x,y)+16,5));
    {
        int value = v_tap_c(ref,stride,padding,x-2,y) + v_tap_c(ref,stride,padding,x+3,y)
                  - 5*(v_tap_c(ref,stride,padding,x-1,y)+v_tap_c(ref,stride,padding,x+2,y))
                  + 20*(v_tap_c(ref,stride,padding,x,y)+v_tap_c(ref,stride,padding,x+1,y));
        return clip_c(ashift_c(value+512,10));
    }
}

void rd_pixels_c_mc_luma(const uint8_t* reference, int width, int height,
                         int stride, int padding, int mvx, int mvy,
                         uint8_t* destination) {
    int base_x = floor_div_c(mvx,4), base_y = floor_div_c(mvy,4);
    int rem_x = mod_c(mvx,4), rem_y = mod_c(mvy,4);
    int qpel = (rem_y<<2)+rem_x;
    int x, y;
    (void)width;
    (void)height;
    for (y = 0; y < 16; ++y) {
        for (x = 0; x < 16; ++x) {
            int a = sample_half_c(reference,stride,padding,hpel0_c[qpel],
                                  base_x+x,base_y+y+(rem_y==3));
            int value = a;
            if (qpel & 5) {
                int b = sample_half_c(reference,stride,padding,hpel1_c[qpel],
                                      base_x+x+(rem_x==3),base_y+y);
                value = (a+b+1)>>1;
            }
            destination[y*16+x] = (uint8_t)value;
        }
    }
}

void rd_pixels_c_mc_chroma(const uint8_t* reference, int width, int height,
                           int stride, int padding, int mvx, int mvy,
                           uint8_t* destination) {
    int base_x = floor_div_c(mvx,8), base_y = floor_div_c(mvy,8);
    int d8x = mod_c(mvx,8), d8y = mod_c(mvy,8);
    int ca = (8-d8x)*(8-d8y), cb = d8x*(8-d8y);
    int cc = (8-d8x)*d8y, cd = d8x*d8y;
    int x, y;
    (void)width;
    (void)height;
    for (y = 0; y < 8; ++y) {
        for (x = 0; x < 8; ++x) {
            int sx = base_x+x, sy = base_y+y;
            int p00 = ref_at_c(reference,stride,padding,sx,sy);
            int p10 = ref_at_c(reference,stride,padding,sx+1,sy);
            int p01 = ref_at_c(reference,stride,padding,sx,sy+1);
            int p11 = ref_at_c(reference,stride,padding,sx+1,sy+1);
            destination[y*8+x] = (uint8_t)((ca*p00+cb*p10+cc*p01+cd*p11+32)>>6);
        }
    }
}
