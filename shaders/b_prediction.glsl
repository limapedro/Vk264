#ifndef VK264_B_PREDICTION_GLSL
#define VK264_B_PREDICTION_GLSL

// General B-picture prediction over the explicit L0/L1 motion records.
// The caller supplies the current MB partition shape; direct prediction keeps
// its separate record path in residual.comp.  Refs are checked against the
// ordered reference-list metadata before any address is formed.
int bPredictionSample(int plane, ivec2 xy, uint mb, int blockX, int blockY,
                      bool partitioned, uint shape) {
    const uint slot = partitioned ? partitionSlot(shape, plane, blockX, blockY) : 0u;
    const bool use0 = bList0Enabled(mb, slot);
    const bool use1 = bList1Enabled(mb, slot);
    const int ref0 = use0 ? bMotionRef(mb, 0, slot) : -1;
    const int ref1 = use1 ? bMotionRef(mb, 1, slot) : -1;
    const bool valid0 = use0 && ref0 >= 0 && ref0 < int(bReferenceCount(0));
    const bool valid1 = use1 && ref1 >= 0 && ref1 < int(bReferenceCount(1));

    int p0 = 0, p1 = 0;
    if (valid0)
        p0 = prediction(plane, xy, bMotionMv(mb, 0, slot), bReferenceAddress(0, ref0));
    if (valid1)
        p1 = prediction(plane, xy, bMotionMv(mb, 1, slot), bReferenceAddress(1, ref1));
    if (valid0 && valid1) {
        // x264_macroblock_bipred_init: list0 weight, with weights summing to 64.
        const int weight0 = bBipredWeight(ref0, ref1);
        return clamp((p0 * weight0 + p1 * (64 - weight0) + 32) >> 6, 0, 255);
    }
    if (valid0) return p0;
    if (valid1) return p1;
    return 128;
}

#endif
