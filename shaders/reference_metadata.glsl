#ifndef VK264_REFERENCE_METADATA_GLSL
#define VK264_REFERENCE_METADATA_GLSL

// Ordered reference metadata follows the parity-counter region.  Relative
// layout is defined and tested by packPictureReferenceInfo in reference_lists.hpp.
uint bMetaBase() { return 16u + pc.mbWidth * pc.mbHeight; }
uint bReferenceCount(int list) { return bWords[bMetaBase() + uint(list)]; }
uint bReferenceSlot(int list, int index) {
    return bWords[bMetaBase() + 2u + uint(list) * 16u + uint(index)];
}
int bColToList0(int ref) { return int(bWords[bMetaBase() + 34u + uint(ref + 2)]); }
int bTemporalScale(int ref) { return int(bWords[bMetaBase() + 52u + uint(ref)]); }
bool bDirectSpatial() { return bWords[10] != 0u; }
#ifndef VK264_B_DIRECT_STANDALONE
// Implicit bipred weights start after the original 68-word metadata prefix.
// The value is the list0 weight; list1 receives 64-value.
int bBipredWeight(int ref0, int ref1) {
    if (ref0 < 0 || ref1 < 0 || ref0 >= int(bReferenceCount(0)) ||
        ref1 >= int(bReferenceCount(1))) return 32;
    return int(bWords[bMetaBase() + 68u + uint(ref0) * 16u + uint(ref1)]);
}
uint bReferenceAddress(int list, int ref) {
    return bReferenceSlot(list, ref) * pc.referenceStrideWords;
}
// BAux[11] enables the raster-causal B direct/residual wavefront.  It is a
// side-channel flag so the 128-byte FrameConfig and paritySubme bits stay intact.
bool bWaveMode() {
    return (bWords[0] != 0u || (pc.aq & (1u << 17u)) != 0u) && bWords[11] != 0u;
}
#endif

#endif
