// Bit-exactness check for the GLSL CABAC port in shaders/cabac.glsl.
// RefCoder is copied from x264 common/cabac.c; GpuCoder mirrors the GLSL
// translation line by line.  Both use tables generated from the same source.
#include "cabac_tables.h"
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <vector>

struct RefCoder {
    int low = 0, range = 0x01FE, queue = -9, outstanding = 0;
    std::vector<uint8_t> out;
    std::vector<uint8_t> state;

    void putbyte() {
        if (queue >= 0) {
            int byteOut = low >> (queue + 10);
            low &= (0x400 << queue) - 1;
            queue -= 8;
            if ((byteOut & 0xff) == 0xff) ++outstanding;
            else {
                int carry = byteOut >> 8;
                int pending = outstanding;
                out.back() = uint8_t(out.back() + carry);
                while (pending-- > 0) out.push_back(uint8_t(carry - 1));
                out.push_back(uint8_t(byteOut));
                outstanding = 0;
            }
        }
    }
    void renorm(int r) {
        int shift = cabacRenormShiftC[r >> 3];
        range = r << shift;
        low <<= shift;
        queue += shift;
        putbyte();
    }
    void decision(int ctx, int b) {
        int s = state[ctx];
        int lps = cabacRangeLpsC[(s >> 1) * 4 + ((range >> 6) - 4)];
        range -= lps;
        if (b != (s & 1)) { low += range; range = lps; }
        state[ctx] = cabacTransitionC[s * 2 + b];
        renorm(range);
    }
    void bypass(int b) { low <<= 1; low += b & range; ++queue; putbyte(); }
    void terminal() { range -= 2; renorm(range); }
    void flush(int frame) {
        low += range - 2; low |= 1; low <<= 9; queue += 9;
        putbyte(); putbyte();
        low <<= -queue; low |= ((0x35a4e4f5u >> (frame & 31)) & 1u) << 10;
        queue = 0; putbyte();
        while (outstanding-- > 0) out.push_back(0xff);
    }
};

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
    void bypass(int b) { low <<= 1; low += b & range; ++queue; putbyte(); }
    void terminal() { range -= 2; renorm(); }
    void flush(int frame) {
        low += range - 2; low |= 1; low <<= 9; queue += 9;
        putbyte(); putbyte();
        low <<= -queue; low |= int(((0x35a4e4f5u >> (frame & 31)) & 1u) << 10);
        queue = 0; putbyte();
        while (outstanding > 0) { writeByte(writeIndex++, 0xff); --outstanding; }
    }
};

int main() {
    RefCoder ref; GpuCoder gpu;
    // A real slice header byte precedes CABAC data; provide one so carry
    // propagation has a valid p[-1] in both implementations.
    ref.out.push_back(0);
    gpu.bytes.push_back(0);
    gpu.writeIndex = 1;
    ref.state.assign(1024, 64); gpu.state.assign(1024, 64);
    for (int i = 0; i < 1024; ++i) {
        ref.decision(i % 64, (i * 7) & 1);
        gpu.decision(i % 64, (i * 7) & 1);
        if (i % 9 == 0) { ref.bypass((i >> 2) & 1); gpu.bypass((i >> 2) & 1); }
        if (i % 37 == 0) { ref.terminal(); gpu.terminal(); }
    }
    ref.flush(17); gpu.flush(17);
    bool ok = ref.out == gpu.bytes;
    std::printf("ref_bytes=%zu gpu_bytes=%zu match=%s\n", ref.out.size(), gpu.bytes.size(),
                ok ? "YES" : "NO");
    if (!ok) for (size_t i = 0; i < std::min(ref.out.size(), gpu.bytes.size()); ++i)
        if (ref.out[i] != gpu.bytes[i]) {
            std::printf("first mismatch at %zu: ref=%02x gpu=%02x\n", i, ref.out[i], gpu.bytes[i]);
            break;
        }
    return ok ? 0 : 1;
}
