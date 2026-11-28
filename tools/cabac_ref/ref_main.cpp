// Standalone reference: x264's own common/cabac.c compiled from source,
// driven with the bins captured from our GPU shader.
#include "cabac_ref_tables.h"
#include "cabac.c"
#include <cstdio>

struct Bin { int ctx, b; bool terminal; };

int main() {
    x264_t h{};
    h.i_frame = 0;
    x264_cabac_init(&h);
    x264_cabac_t cb{};
    uint8_t buffer[512]{};
    cb.p_start = buffer; cb.p = buffer; cb.p_end = buffer + sizeof(buffer);
    x264_cabac_context_init(&h, &cb, 2 /* I slice */, 30, 0);
    x264_cabac_encode_init_core(&cb);

    // Captured from shaders/cabac.comp for the flat grey IDR frame.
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
        if (bin.terminal) x264_cabac_encode_terminal_c(&cb);
        else x264_cabac_encode_decision_c(&cb, bin.ctx, bin.b);
    }
    std::printf("x264 bytes=%d\n", int(cb.p - cb.p_start));
    for (int i = 0; i < int(cb.p - cb.p_start); ++i) std::printf("%02x", buffer[i]);
    std::printf("\n");
    std::printf("state after MB0: 3=%d 4=%d 6=%d 7=%d 9=%d 10=%d 105=%d\n",
                cb.state[3], cb.state[4], cb.state[6], cb.state[7], cb.state[9], cb.state[10], cb.state[105]);
    return 0;
}
