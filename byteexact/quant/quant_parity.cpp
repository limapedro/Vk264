// Quantizer parity driver (Asuka Wave 2).
//
// Upstream side: table generation transcribed from x264-master/common/set.c
// (SHIFT/DIV :28-29, quant4_scale/dequant4_scale :31-48, deadzone :81-83,
// def tables :130-137, flat scaling :146-153, per-QP mf/bias :164-185) and
// QUANT_ONE / dequant_4x4 from x264-master/common/quant.c:50-57,112-128.
// Flat CQM only (scaling list = 16), matching our SPS.
//
// Shader side: the scalar formulas now in shaders/transform.glsl
// (quantize/dequantize), transcribed below. The shader functions are
// per-coefficient scalar integer ops (no parallelism), so CPU transcription
// + stream-level tests are the verification strategy (see README.md).
#include <cstdint>
#include <cstdio>

static const uint16_t quant4_scale[6][3] = {
    {13107,8066,5243},{11916,7490,4660},{10082,6554,4194},
    {9362,5825,3647},{8192,5243,3355},{7282,4559,2893}};
static const uint8_t dequant4_scale[6][3] = {
    {10,13,16},{11,14,18},{13,16,20},{14,18,23},{16,20,25},{18,23,29}};

#define SHIFT(x,s) ((s)<=0 ? (x)<<-(s) : ((x)+(1<<((s)-1)))>>(s))
#define DIV(n,d) (((n) + ((d)>>1)) / (d))

// upstream generation, flat lists, i_list in {0=4IY,1=4PY,2=4IC,3=4PC}
static uint16_t quant_mf[4][52][16];
static uint16_t quant_bias[4][52][16];
static int dequant_mf[4][6][16];

static void gen_upstream() {
    const int deadzone[4] = {32-11, 32-21, 32-11, 32-21}; // dz={21 inter,11 intra}
    for (int q = 0; q < 6; q++)
        for (int i = 0; i < 16; i++) {
            int j = (i&1) + ((i>>2)&1);
            for (int l = 0; l < 4; l++) {
                dequant_mf[l][q][i] = dequant4_scale[q][j] * 16;
            }
        }
    for (int q = 0; q <= 51; q++)
        for (int l = 0; l < 4; l++)
            for (int i = 0; i < 16; i++) {
                int base = DIV(quant4_scale[q%6][(i&1)+((i>>2)&1)] * 16, 16);
                int j = SHIFT(base, q/6 - 1);
                quant_mf[l][q][i] = (uint16_t)j;
                int b = DIV(deadzone[l]<<10, j);
                int bmax = (1<<15)/j;
                quant_bias[l][q][i] = b < bmax ? b : bmax;
            }
}

static int upstream_quant(int coef, int qp, int idx, int list, bool dc) {
    uint32_t mf = quant_mf[list][qp][idx];
    uint32_t f = quant_bias[list][qp][idx];
    if (dc) { mf >>= 1; f <<= 1; }
    if (coef > 0) return (int)(((f + (uint32_t)coef) * mf) >> 16);
    return -(int)(((f + (uint32_t)(-coef)) * mf) >> 16);
}

static int upstream_dequant(int level, int qp, int idx, int list) {
    const int i_mf = qp % 6;
    const int i_qbits = qp/6 - 4;
    int x = level * dequant_mf[list][i_mf][idx];
    if (i_qbits >= 0) return x * (1 << i_qbits);
    int f = 1 << (-i_qbits-1);
    return (x + f) >> (-i_qbits);
}

// --- shader formulas (transcription of shaders/transform.glsl) ---
static const int quantScale[18] = {13107,8066,5243,11916,7490,4660,
    10082,6554,4194,9362,5825,3647,8192,5243,3355,7282,4559,2893};
static const int inverseScale[18] = {10,13,16,11,14,18,13,16,20,
    14,18,23,16,20,25,18,23,29};
static int category(int index) { return (index & 1) + ((index >> 2) & 1); }
static int qshift(int x, int s) { return s <= 0 ? x << -s : (x + (1 << (s-1))) >> s; }

static int shader_quantize(int value, int qp, int index, int extraShift, bool intra) {
    int base = quantScale[3*(qp%6) + category(index)];
    int mf = qshift(base, qp/6 - 1);
    int dz = intra ? 21 : 11;
    int b1 = ((dz<<10) + (mf>>1)) / mf, b2 = 32768 / mf;
    int bias = b1 < b2 ? b1 : b2;
    if (extraShift != 0) { mf >>= 1; bias <<= 1; }
    uint32_t magnitude = (uint32_t)(bias + (value < 0 ? -value : value)) * (uint32_t)mf >> 16;
    return value < 0 ? -(int)magnitude : (int)magnitude;
}

static int shader_dequantize(int value, int qp, int index) {
    int dmf = inverseScale[3*(qp%6) + category(index)] * 16;
    int qbits = qp/6 - 4;
    if (qbits >= 0) return value * dmf * (1 << qbits);
    int f = 1 << (-qbits-1);
    return (value * dmf + f) >> (-qbits);
}

int main() {
    gen_upstream();
    long fails = 0, checks = 0;
    // quantize: all QP, all positions, all lists (intra<->list parity:
    // intra shader flag must match lists 0/2, inter lists 1/3), coef sweep
    for (int qp = 0; qp <= 51; qp++)
        for (int idx = 0; idx < 16; idx++) {
            bool intra = idx % 2 == 0; // exercise both; compare against both list kinds below
            (void)intra;
            for (int list = 0; list < 4; list++) {
                bool isIntraList = (list == 0 || list == 2);
                for (int dc = 0; dc <= 1; dc++) {
                    if (dc && idx != 0) continue; // DC callers use index 0
                    for (int coef = -9000; coef <= 9000; coef++) {
                        int up = upstream_quant(coef, qp, idx, list, dc != 0);
                        int sh = shader_quantize(coef, qp, idx, dc, isIntraList);
                        checks++;
                        if (up != sh) { if (fails < 5) printf("Q mismatch qp=%d idx=%d list=%d dc=%d coef=%d up=%d sh=%d\n", qp, idx, list, dc, coef, up, sh); fails++; }
                    }
                }
            }
            for (int list = 0; list < 4; list++)
                for (int level = -3000; level <= 3000; level++) {
                    int up = upstream_dequant(level, qp, idx, list);
                    int sh = shader_dequantize(level, qp, idx);
                    checks++;
                    if (up != sh) { if (fails < 5) printf("D mismatch qp=%d idx=%d list=%d level=%d up=%d sh=%d\n", qp, idx, list, level, up, sh); fails++; }
                }
        }
    printf("checks=%ld fails=%ld\n", checks, fails);
    return fails != 0;
}
