// RD cost tables — generated verbatim from x264-master, do not edit by hand.
// Regenerate: python byteexact/rdo-costs/gen_rdcost.py
// Sources: common/tables.c (lambda/lambda2/chroma-offset),
// common/bitstream.h (ue_size_tab), encoder/analyse.c (mb-type cost tables).
const int lambdaTab[82] = int[82](
    1, 1, 1, 1, 1, 1, 1, 1,
    1, 1, 1, 1, 1, 1, 1, 1,
    2, 2, 2, 2, 3, 3, 3, 4,
    4, 4, 5, 6, 6, 7, 8, 9,
    10, 11, 13, 14, 16, 18, 20, 23,
    25, 29, 32, 36, 40, 45, 51, 57,
    64, 72, 81, 91, 102, 114, 128, 144,
    161, 181, 203, 228, 256, 287, 323, 362,
    406, 456, 512, 575, 645, 724, 813, 912,
    1024, 1149, 1290, 1448, 1625, 1825, 2048, 2299,
    2580, 2896
);

const int lambda2Tab[82] = int[82](
    14, 18, 22, 28, 36, 45, 57, 72,
    91, 115, 145, 182, 230, 290, 365, 460,
    580, 731, 921, 1161, 1462, 1843, 2322, 2925,
    3686, 4644, 5851, 7372, 9289, 11703, 14745, 18578,
    23407, 29491, 37156, 46814, 58982, 74313, 93628, 117964,
    148626, 187257, 235929, 297252, 374514, 471859, 594505, 749029,
    943718, 1189010, 1498059, 1887436, 2378021, 2996119, 3774873, 4756042,
    5992238, 7549747, 9512085, 11984476, 15099494, 19024170, 23968953, 30198988,
    38048341, 47937906, 60397977, 76096683, 95875813, 120795955, 134217727, 134217727,
    134217727, 134217727, 134217727, 134217727, 134217727, 134217727, 134217727, 134217727,
    134217727, 134217727
);

const int chromaLambda2OffsetTab[37] = int[37](
    16, 20, 25, 32, 40, 50, 64, 80,
    101, 128, 161, 203, 256, 322, 406, 512,
    645, 812, 1024, 1290, 1625, 2048, 2580, 3250,
    4096, 5160, 6501, 8192, 10321, 13003, 16384, 20642,
    26007, 32768, 41285, 52015, 65535
);

const int ueSizeTab[256] = int[256](
    1, 1, 3, 3, 5, 5, 5, 5,
    7, 7, 7, 7, 7, 7, 7, 7,
    9, 9, 9, 9, 9, 9, 9, 9,
    9, 9, 9, 9, 9, 9, 9, 9,
    11, 11, 11, 11, 11, 11, 11, 11,
    11, 11, 11, 11, 11, 11, 11, 11,
    11, 11, 11, 11, 11, 11, 11, 11,
    11, 11, 11, 11, 11, 11, 11, 11,
    13, 13, 13, 13, 13, 13, 13, 13,
    13, 13, 13, 13, 13, 13, 13, 13,
    13, 13, 13, 13, 13, 13, 13, 13,
    13, 13, 13, 13, 13, 13, 13, 13,
    13, 13, 13, 13, 13, 13, 13, 13,
    13, 13, 13, 13, 13, 13, 13, 13,
    13, 13, 13, 13, 13, 13, 13, 13,
    13, 13, 13, 13, 13, 13, 13, 13,
    15, 15, 15, 15, 15, 15, 15, 15,
    15, 15, 15, 15, 15, 15, 15, 15,
    15, 15, 15, 15, 15, 15, 15, 15,
    15, 15, 15, 15, 15, 15, 15, 15,
    15, 15, 15, 15, 15, 15, 15, 15,
    15, 15, 15, 15, 15, 15, 15, 15,
    15, 15, 15, 15, 15, 15, 15, 15,
    15, 15, 15, 15, 15, 15, 15, 15,
    15, 15, 15, 15, 15, 15, 15, 15,
    15, 15, 15, 15, 15, 15, 15, 15,
    15, 15, 15, 15, 15, 15, 15, 15,
    15, 15, 15, 15, 15, 15, 15, 15,
    15, 15, 15, 15, 15, 15, 15, 15,
    15, 15, 15, 15, 15, 15, 15, 15,
    15, 15, 15, 15, 15, 15, 15, 15,
    15, 15, 15, 15, 15, 15, 15, 15
);

const int mbBCostTable[19] = int[19](
    9, 9, 9, 9, 0, 0, 0, 1,
    3, 7, 7, 7, 3, 7, 7, 7,
    5, 9, 0
);

const int mbB16x8CostTable[17] = int[17](
    0, 0, 0, 0, 0, 0, 0, 0,
    5, 7, 7, 7, 5, 7, 9, 9,
    9
);

const int subMbBCostTable[13] = int[13](
    7, 5, 5, 3, 7, 5, 7, 3,
    7, 7, 7, 5, 1
);

const int subMbPCostTable[4] = int[4](
    5, 3, 3, 1
);


int lambdaQp(int qp) { return lambdaTab[clamp(qp, 0, 81)]; }
int lambda2Qp(int qp) { return lambda2Tab[clamp(qp, 0, 81)]; }
// bit cost in RD units: ((bits * lambda2) + 128) >> 8  (rdo.c rd_cost_mb CAVLC form)
int rdBitCost(int qp, int bits) { return (bits * lambda2Qp(qp) + 128) >> 8; }
// master: common/bitstream.h:278-307
int bsSizeUe(int val) { return ueSizeTab[val + 1]; }
int bsSizeUeBig(int val) {
    return val < 255 ? ueSizeTab[val + 1] : ueSizeTab[(val + 1) >> 8] + 16;
}
int bsSizeSe(int val) {
    int tmp = 1 - val * 2;
    if (tmp < 0) tmp = val * 2;
    return tmp < 256 ? ueSizeTab[tmp] : ueSizeTab[tmp >> 8] + 16;
}
int bsSizeTe(int x, int val) { return x == 1 ? 1 : ueSizeTab[val + 1]; }
// master: encoder/analyse.c:186-188 logs[], :155-156 cost_mv (float log2;
// GLSL log2 may differ from C log2f by <1ulp — integer results can differ
// only when lambda*logs sits within that ulp of a .5 boundary; see README).
int costMv(int qp, int mvd) {
    int i = abs(mvd);
    float l = i == 0 ? 0.718f : 2.0f * log2(float(i) + 1.0f) + 1.718f;
    return min(int(float(lambdaQp(qp)) * l + 0.5f), 65535);
}
// master: encoder/analyse.c:160 cost_table->ref[qp][i][j]
int costRef(int qp, int i, int j) {
    return i == 0 ? 0 : min(lambdaQp(qp) * bsSizeTe(i, j), 65535);
}
int costI4x4Mode(int qp, int i) { return 3 * lambdaQp(qp) * int(i != 8); }
