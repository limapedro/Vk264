// SPDX-License-Identifier: GPL-2.0-or-later
// Adapted by copying the pattern of x264-vulkan/vulkan/bit_writer.glsl
// (itself translated from common/bitstream.h, WORD_SIZE==8 path).
// Difference: the byte sink is selected by `buf` (0 = private scratch
// array `scratch`, 1 = storage buffer `obyte`) instead of a fixture
// record, which is what the SEI payload builders in encoder/set.c need
// (inner tmp_buf writer + outer writer).
struct Writer {
    int start, pointer, left;
    uint low, high;
};

uint gScratch[8192];

uint rdB(int buf, int p) { return buf == 0 ? gScratch[p] : obyte[p]; }
void wrB(int buf, int p, uint v) {
    if (buf == 0) gScratch[p] = v; else obyte[p] = v;
}
uint readBigEndian(int buf, int p) {
    return (rdB(buf, p) << 24) | (rdB(buf, p + 1) << 16)
         | (rdB(buf, p + 2) << 8) | rdB(buf, p + 3);
}
void writeBigEndian(int buf, int p, uint word) {
    for (int i = 0; i < 4; ++i) wrB(buf, p + i, (word >> (24 - 8 * i)) & 255u);
}
void bsRealign(int buf, inout Writer writer) {
    int offset = writer.pointer & 3;
    if (offset == 0) return;
    writer.pointer -= offset;
    writer.left = 64 - 8 * offset;
    writer.low = readBigEndian(buf, writer.pointer) >> ((4 - offset) * 8);
    writer.high = 0u;
}
int bsPos(Writer writer) {
    return 8 * (writer.pointer - writer.start) + 64 - writer.left;
}
void bsAppend(inout Writer writer, int count, uint bits) {
    // x264's 64-bit reservoir represented by a pair of 32-bit registers.
    if (count == 32) {
        writer.high = writer.low;
        writer.low = 0u;
    } else if (count != 0) {
        writer.high = (writer.high << count) | (writer.low >> (32 - count));
        writer.low <<= count;
    }
    writer.low |= bits;
    writer.left -= count;
}
void bsWrite(int buf, inout Writer writer, int count, uint bits) {
    bsAppend(writer, count, bits);
    if (writer.left <= 32) {
        int shift = 32 - writer.left;
        uint word = shift == 0 ? writer.low : (writer.low >> shift) | (writer.high << (32 - shift));
        writeBigEndian(buf, writer.pointer, word);
        writer.pointer += 4;
        writer.left += 32;
    }
}
void bsWrite1(int buf, inout Writer writer, uint bit) {
    bsAppend(writer, 1, bit);
    if (writer.left == 32) {
        writeBigEndian(buf, writer.pointer, writer.low);
        writer.pointer += 4;
        writer.left = 64;
    }
}
void bsFlush(int buf, inout Writer writer) {
    writeBigEndian(buf, writer.pointer, writer.low << (writer.left & 31));
    writer.pointer += 8 - (writer.left >> 3);
    writer.left = 64;
}
int golombSize(uint codeword) { return 2 * findMSB(codeword) + 1; }
uint signedCodeword(int value) { return uint(value <= 0 ? 1 - 2 * value : 2 * value); }

void bsWrite32(int buf, inout Writer writer, uint value) {
    bsWrite(buf, writer, 16, value >> 16);
    bsWrite(buf, writer, 16, value);
}
void bsWriteUeBig(int buf, inout Writer writer, uint value) {
    uint codeword = value + 1u;
    int zeros = findMSB(codeword);
    bsWrite(buf, writer, zeros, 0u);
    bsWrite(buf, writer, zeros + 1, codeword);
}
void bsWriteSe(int buf, inout Writer writer, int value) {
    uint codeword = signedCodeword(value);
    bsWrite(buf, writer, golombSize(codeword), codeword);
}
void bsTrailing(int buf, inout Writer writer) {
    bsWrite1(buf, writer, 1u);
    bsWrite(buf, writer, writer.left & 7, 0u);
}
void bsAlign10(int buf, inout Writer writer) {
    if ((writer.left & 7) != 0)
        bsWrite(buf, writer, writer.left & 7, uint(1 << ((writer.left & 7) - 1)));
    bsFlush(buf, writer);
}
int bsSizeSe(int value) { return golombSize(signedCodeword(value)); }
