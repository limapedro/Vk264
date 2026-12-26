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

#endif
