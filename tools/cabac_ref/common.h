#pragma once
// Minimal stand-in for x264 common.h, sufficient to compile common/cabac.c
// as a standalone reference coder.
#include <stdint.h>
#include <string.h>

static inline int x264_clz(uint32_t x) {
    if (x == 0) return 32;
    int n = 0;
    while ((x & 0x80000000u) == 0u) { x <<= 1; ++n; }
    return n;
}

#define QP_MAX_SPEC 51
#define X264_MIN(a, b) ((a) < (b) ? (a) : (b))
#define ALIGNED_64(x) x

static inline int x264_clip3(int v, int lo, int hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}

#define CHROMA444 0
#define SLICE_TYPE_I 2

struct x264_t {
    int i_frame;
};

struct x264_cabac_t {
    int i_low, i_range, i_queue, i_bytes_outstanding;
    uint8_t* p_start;
    uint8_t* p;
    uint8_t* p_end;
    int f8_bits_encoded;
    uint8_t state[1024];
    uint8_t padding[12];
};
