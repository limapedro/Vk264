// Our GLSL CABAC coder logic, driven with x264 context init and the captured bins.
#include "cabac_tables.h"
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <vector>

struct GpuCoder {
    int low = 0, range = 0x01FE, queue = -9, outstanding = 0, writeIndex = 0;
    std::vector<uint8_t> bytes;
    std::vector<uint8_t> state;

    int readByte(int index) const { return index < 0 ? 0 : bytes[index]; }
    void writeByte(int index, int value) {
        if (index < 0) return;
        if (index >= int(bytes.size())) bytes.resize(index + 1, 0);
        bytes[index] = uint8_t(value);
    }
    void putbyte() {
        if (queue < 0) return;
        int byteOut = low >> (queue + 10);
        low &= (0x400 << queue) - 1;
        queue -= 8;
        if ((byteOut & 0xff) == 0xff) ++outstanding;
        else {
            int carry = byteOut >> 8;
            int pending = outstanding;
            writeByte(writeIndex - 1, readByte(writeIndex - 1) + carry);
            while (pending > 0) { writeByte(writeIndex++, carry - 1); --pending; }
            writeByte(writeIndex++, byteOut);
            outstanding = 0;
        }
    }
    void renorm() {
        int shift = cabacRenormShiftC[range >> 3];
        range <<= shift; low <<= shift; queue += shift; putbyte();
    }
    void decision(int ctx, int b) {
        int s = state[ctx];
        int lps = cabacRangeLpsC[(s >> 1) * 4 + ((range >> 6) - 4)];
        range -= lps;
        if (b != (s & 1)) { low += range; range = lps; }
        state[ctx] = cabacTransitionC[s * 2 + b];
        renorm();
    }
    void terminal() { range -= 2; renorm(); }
    void initContexts(int qp) {
        state.assign(1024, 0);
        for (int j = 0; j < 460; ++j) {
            int a = cabaccabac_context_init_IC[2 * j];
            int b = cabaccabac_context_init_IC[2 * j + 1];
            int s = std::clamp(((a * qp) >> 4) + b, 1, 126);
            state[j] = uint8_t(std::min(s, 127 - s) * 2 + (s >> 6));
        }
    }
};

struct Bin { int ctx, b; bool terminal; };

int main() {
    GpuCoder c;
    c.initContexts(30);
    const Bin bins[] = {
        {3,1,false}, {-1,0,true}, {6,0,false}, {7,0,false}, {9,1,false}, {10,0,false},
        {105,0,false},{106,0,false},{107,0,false},{108,0,false},{109,0,false},{110,0,false},
        {111,0,false},{112,0,false},{113,0,false},{114,0,false},{115,0,false},{116,0,false},
        {117,0,false},{118,0,false},{119,0,false},{120,0,false}, {60,0,false},
        {4,1,false}, {-1,0,true}, {6,0,false}, {7,0,false}, {9,0,false}, {10,1,false},
        {105,0,false},{106,0,false},{107,0,false},{108,0,false},{109,0,false},{110,0,false},
        {111,0,false},{112,0,false},{113,0,false},{114,0,false},{115,0,false},{116,0,false},
        {117,0,false},{118,0,false},{119,0,false},{120,0,false}, {60,0,false},
    };
    for (const Bin& bin : bins) {
        if (bin.terminal) c.terminal();
        else c.decision(bin.ctx, bin.b);
    }
    std::printf("gpu bytes=%zu\n", c.bytes.size());
    for (uint8_t b : c.bytes) std::printf("%02x", b);
    std::printf("\nstate after MB0: 3=%d 4=%d 6=%d 7=%d 9=%d 10=%d 105=%d\n",
                c.state[3], c.state[4], c.state[6], c.state[7], c.state[9], c.state[10], c.state[105]);
    return 0;
}
