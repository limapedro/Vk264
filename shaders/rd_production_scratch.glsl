#ifndef VK264_RD_PRODUCTION_SCRATCH_GLSL
#define VK264_RD_PRODUCTION_SCRATCH_GLSL

// Per-MB scratch layout in MacroblockBodies.  This storage is written by the
// residual analysis pass and consumed by the separate RD pipeline before the
// entropy passes reuse mbBody for bitstream bodies.  It is only enabled for
// the constrained subme=7 I/P profile; other profiles never touch it.
const int RD_BODY_I16_Y = 0;       // 256 words
const int RD_BODY_CHROMA = 256;   // 64 U words + 64 V words
const int RD_BODY_I4_Y = 384;     // 256 words
const int RD_BODY_META = 640;     // remaining 128 words

const int RD_META_I16_VALID = 0;
const int RD_META_I4_VALID = 1;
const int RD_META_I16_MODE = 2;
const int RD_META_CHROMA_MODE = 3;
const int RD_META_I4_ACTUAL = 4;  // 16 scan8 modes
const int RD_META_I4_PRED = 20;   // 16 scan8 predicted modes
const int RD_META_MV_X = 36;
const int RD_META_MV_Y = 37;
const int RD_META_REF = 38;
const int RD_META_COST = 39;
const int RD_META_INTRA_SATD = 40;
const int RD_META_I4_SATD = 41;
const int RD_META_VALID = 42;

bool rdCaptureEnabled() {
    return parityMode() && intra46Mode() && paritySubme() == 7u &&
        !bFrame() && pc.partitions == 0u && pc.subpel == 0u &&
        pc.deblock == 0u && pc.references <= 3u && !trellisMode() &&
#if defined(VK264_CABAC_P_RD) || defined(VK264_CABAC_SERIAL)
        !pictureAq() && !bWaveMode();
#elif defined(VK264_CABAC_RD)
        (!cabacMode() || idr()) && !pictureAq() && !bWaveMode();
#else
        !cabacMode() && !pictureAq() && !bWaveMode();
#endif
}

uint rdBodyBase(uint mb) { return mb * mbBodyWords; }

#endif
