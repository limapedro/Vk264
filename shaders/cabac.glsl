// GPU CABAC arithmetic coder, ported verbatim from x264 common/cabac.c.
// Requires the including shader to declare two std430 buffers:
//   uint cabacStates[]  - 1024 context states (one byte per uint)
//   uint cabacBytes[]   - RBSP payload (one byte per uint)
// and a uint uniform/constant `cabacFrameIndex` for the flush pattern.
#include "cabac_tables.glsl"

int cabacLow, cabacRange, cabacQueue, cabacOutstanding, cabacWriteIndex;

void cabacInit() {
    cabacLow = 0;
    cabacRange = 0x01FE;
    cabacQueue = -9;
    cabacOutstanding = 0;
}

int cabacReadByte(int index) {
    if (index < 0) return 0;
    return int((cabacBytes[index >> 2u] >> (8u * (uint(index) & 3u))) & 255u);
}

void cabacWriteByte(int index, int value) {
    if (index < 0) return;
    uint shift = 8u * (uint(index) & 3u);
    uint mask = ~(255u << shift);
    cabacBytes[index >> 2u] = (cabacBytes[index >> 2u] & mask) | ((uint(value) & 255u) << shift);
}

void cabacPutByte() {
    if (cabacQueue < 0) return;
    int byteOut = cabacLow >> (cabacQueue + 10);
    cabacLow &= (0x400 << cabacQueue) - 1;
    cabacQueue -= 8;
    if ((byteOut & 0xff) == 0xff) {
        ++cabacOutstanding;
    } else {
        int carry = byteOut >> 8;
        int pending = cabacOutstanding;
        cabacWriteByte(cabacWriteIndex - 1, cabacReadByte(cabacWriteIndex - 1) + carry);
        while (pending > 0) {
            cabacWriteByte(cabacWriteIndex++, carry - 1);
            --pending;
        }
        cabacWriteByte(cabacWriteIndex++, byteOut);
        cabacOutstanding = 0;
    }
}

void cabacRenorm() {
    int shift = cabacRenormShift[cabacRange >> 3];
    cabacRange <<= shift;
    cabacLow <<= shift;
    cabacQueue += shift;
    cabacPutByte();
}

void cabacDecision(int ctx, int b) {
    int state = int(cabacStates[ctx]);
    int lps = cabacRangeLps[(state >> 1) * 4 + ((cabacRange >> 6) - 4)];
    cabacRange -= lps;
    if (b != (state & 1)) {
        cabacLow += cabacRange;
        cabacRange = lps;
    }
    cabacStates[ctx] = uint(cabacTransition[state * 2 + b]);
    cabacRenorm();
}

void cabacBypass(int b) {
    cabacLow <<= 1;
    cabacLow += b & cabacRange;
    ++cabacQueue;
    cabacPutByte();
}

void cabacTerminal() {
    cabacRange -= 2;
    cabacRenorm();
}

// x264's Exp-Golomb bypass encoder for MVD and coefficient levels.
const int cabacBypassLut[16] = int[16](
    -1, 2, 20, 104, 464, 1952, 8000, 32384,
    129920, 522240, 2093056, 8386560, 33554432, 134152192, 536854528, 2145386496);

void cabacUeBypass(int expBits, int value) {
    uint v = uint(value + (1 << expBits));
    int k = 31 - int(findMSB(v));
    uint x = uint(cabacBypassLut[k - expBits] << expBits) + v;
    k = 2 * k + 1 - expBits;
    int i = ((k - 1) & 7) + 1;
    while (k > 0) {
        k -= i;
        cabacLow <<= i;
        cabacLow += int((x >> uint(k)) & 255u) * cabacRange;
        cabacQueue += i;
        cabacPutByte();
        i = 8;
    }
}

void cabacFlush(int frameIndex) {
    cabacLow += cabacRange - 2;
    cabacLow |= 1;
    cabacLow <<= 9;
    cabacQueue += 9;
    cabacPutByte();
    cabacPutByte();
    cabacLow <<= -cabacQueue;
    cabacLow |= int(((0x35a4e4f5u >> uint(frameIndex & 31)) & 1u) << 10);
    cabacQueue = 0;
    cabacPutByte();
    while (cabacOutstanding > 0) {
        cabacWriteByte(cabacWriteIndex++, 0xff);
        --cabacOutstanding;
    }
}
