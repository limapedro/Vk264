const int quantScale[18] = int[18](13107,8066,5243,11916,7490,4660,
    10082,6554,4194,9362,5825,3647,8192,5243,3355,7282,4559,2893);
const int inverseScale[18] = int[18](10,13,16,11,14,18,13,16,20,
    14,18,23,16,20,25,18,23,29);
const int chromaMap[22] = int[22](29,30,31,32,32,33,34,34,35,35,36,36,37,37,37,38,38,38,39,39,39,39);

// PPS signals chroma_qp_index_offset = -2 (as x264 does), so the decoder
// derives qPC from clip(slice_qp - 2) through the chroma QP table; the
// encoder must quantize chroma with exactly that effective QP.
int chromaQp(int qp) { int q = clamp(qp - (parityMode() ? 0 : 2), 0, 51); return q < 30 ? q : chromaMap[q - 30]; }
int category(int index) { return (index & 1) + ((index >> 2) & 1); }

// master: common/set.c:28-29 SHIFT/DIV macros; :81-83 deadzone factors;
// :130-152 flat-list quant/dequant bases; :170-180 per-QP mf/bias generation;
// common/quant.c:50-57 QUANT_ONE; :112-128 dequant_4x4.
// Flat CQM (scaling list = 16 everywhere): quant base = quant4_scale[qp%6][cat],
// dequant base = dequant4_scale[qp%6][cat] * 16. Deadzone factor by list:
// intra lists (4IY/4IC) = 32-11 = 21, inter lists (4PY/4PC) = 32-21 = 11
// (i_luma_deadzone = {21 inter, 11 intra}, common/base.c:456-457). Luma and
// chroma deadzone factors coincide per intra/inter flag, so one formula
// serves both planes.
int quantShift(int x, int s) { return s <= 0 ? x << -s : (x + (1 << (s - 1))) >> s; }

int quantize(int value, int qp, int index, int extraShift, bool intra) {
    int base = quantScale[3 * (qp % 6) + category(index)];
    int mf = quantShift(base, qp / 6 - 1);
    int dz = intra ? 21 : 11;
    int bias = min(((dz << 10) + (mf >> 1)) / mf, 32768 / mf);
    if (extraShift != 0) { mf >>= 1; bias <<= 1; } // DC callers: mf>>1, bias<<1 (macroblock.c:219,313,425)
    uint magnitude = (uint(bias + abs(value)) * uint(mf)) >> 16;
    return value < 0 ? -int(magnitude) : int(magnitude);
}

int dequantize(int value, int qp, int index) {
    int dmf = inverseScale[3 * (qp % 6) + category(index)] * 16;
    int qbits = qp / 6 - 4;
    if (qbits >= 0) return value * dmf * (1 << qbits);
    int f = 1 << (-qbits - 1);
    return (value * dmf + f) >> (-qbits);
}

// master: common/tables.c:373-383 decimate tables (JVT-B118).
const int decimateTable4[16] = int[16](3,2,2,1,1,1,0,0,0,0,0,0,0,0,0,0);
const int decimateTable8[64] = int[64](
    3,3,3,3,2,2,2,2,2,2,2,2,1,1,1,1,
    1,1,1,1,1,1,1,1,0,0,0,0,0,0,0,0,
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0);

// Exact CAVLC residual bit count (lengths only), mirroring
// x264-vulkan/vulkan/cavlc_residual.glsl writeCavlcResidual/encodeLevel
// and master encoder/cavlc.c:121-196. Uses the same codes[] table
// (host-uploaded, layout.glsl binding 8): entry length = entry>>16.
int cavlcLevelBits(int code, int suffix) {
    int prefixLength = code >> suffix;
    if (prefixLength < 14 || (suffix != 0 && prefixLength == 14)) {
        return prefixLength + 1 + suffix;
    } else if (suffix == 0 && code < 30) {
        return 19;
    } else {
        uint escape = uint(code - (15 << suffix) - (suffix == 0 ? 15 : 0));
        int tail = 12;
        while (escape >= (1u << tail)) {
            escape -= 1u << tail;
            ++tail;
        }
        return tail + 4 + tail;
    }
}

int cavlcBlockBits(int samples[16], int nc, int count, bool chromaDc) {
    int level[16], gap[16];
    int total = 0, last = -1;
    for (int i = 0; i < count; ++i) {
        int v = samples[i];
        if (v == 0) continue;
        level[total] = v;
        gap[total++] = i - last - 1;
        last = i;
    }
    int trailing = 0;
    for (int i = total - 1; i >= 0 && trailing < 3; --i) {
        if (abs(level[i]) != 1) break;
        ++trailing;
    }
    int table = chromaDc ? 4 : (nc < 2 ? 0 : nc < 4 ? 1 : nc < 8 ? 2 : 3);
    int bits = int(codes[uint((table * 17 + total) * 4 + trailing)] >> 16);
    if (total == 0) return bits;
    bits += trailing; // sign bits
    int suffix = int(total > 10 && trailing < 3);
    for (int i = trailing; i < total; ++i) {
        int value = level[total - 1 - i];
        int code = 2 * abs(value) - (value > 0 ? 2 : 1);
        if (i == trailing && trailing < 3) code -= 2;
        bits += cavlcLevelBits(code, suffix);
        suffix = max(suffix, 1);
        if (suffix < 6 && abs(value) > (3 << (suffix - 1))) ++suffix;
    }
    int zeros = last + 1 - total;
    if (total != count) {
        int index = chromaDc ? 596 + 4 * total : 340 + 16 * total;
        bits += int(codes[uint(index + zeros)] >> 16);
    }
    for (int i = total - 1; i > 0 && zeros != 0; --i) {
        bits += int(codes[uint(612 + 15 * min(zeros, 7) + gap[i])] >> 16);
        zeros -= gap[i];
    }
    return bits;
}

ivec4 forward4(ivec4 v) {
    int a = v.x + v.w, b = v.y + v.z;
    int c = v.y - v.z, d = v.x - v.w;
    return ivec4(a + b, 2 * d + c, a - b, d - 2 * c);
}

ivec4 inverse4(ivec4 v) {
    int a = v.x + v.z, b = v.x - v.z;
    int c = (v.y >> 1) - v.w, d = v.y + (v.w >> 1);
    return ivec4(a + d, b + c, b - c, a - d);
}

ivec4 hadamard4(ivec4 v) {
    int a = v.x + v.w, b = v.y + v.z;
    int c = v.y - v.z, d = v.x - v.w;
    return ivec4(a + b, d + c, a - b, d - c);
}

ivec4 hadamard2x2(ivec4 v) {
    int a = v.x + v.y, b = v.z + v.w;
    int c = v.x - v.y, d = v.z - v.w;
    return ivec4(a + b, c + d, a - b, c - d);
}

// SHADER: SATD of a 4x4 residual block.  x264's intra mode search uses the
// same Hadamard transform (common/pixel.c satd4 + encoder/analyse.c:700).
int satd4x4(ivec4 block[4]) {
    for (int y = 0; y < 4; ++y) block[y] = hadamard4(block[y]);
    int total = 0;
    for (int x = 0; x < 4; ++x) {
        ivec4 column = hadamard4(ivec4(block[0][x], block[1][x], block[2][x], block[3][x]));
        total += abs(column.x) + abs(column.y) + abs(column.z) + abs(column.w);
    }
    return total;
}

// x264's 8x8 SA8D uses a full 8x8 Hadamard magnitude followed by
// (sum+2)>>2. Keep the same flattened butterflies as the scalar C port.
int sa8d8x8(int block[64]) {
    for (int gap = 1; gap < 8; gap <<= 1) {
        for (int i = 0; i < 64; ++i) {
            if ((i & gap) == 0) {
                int a = block[i], d = block[i + gap];
                block[i] = a + d;
                block[i + gap] = a - d;
            }
        }
    }
    for (int gap = 8; gap < 64; gap <<= 1) {
        for (int i = 0; i < 64; ++i) {
            if ((i & gap) == 0) {
                int a = block[i], d = block[i + gap];
                block[i] = a + d;
                block[i + gap] = a - d;
            }
        }
    }
    int sum = 0;
    for (int i = 0; i < 64; ++i) sum += abs(block[i]);
    return (sum + 2) >> 2;
}

void inverseBlock(inout ivec4 rows[4]) {
    for (int y = 0; y < 4; ++y) rows[y] = inverse4(rows[y]);
    for (int x = 0; x < 4; ++x) {
        ivec4 v = inverse4(ivec4(rows[0][x], rows[1][x], rows[2][x], rows[3][x]));
        for (int y = 0; y < 4; ++y) rows[y][x] = (v[y] + 32) >> 6;
    }
}
