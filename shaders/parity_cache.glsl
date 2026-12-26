#ifndef VK264_PARITY_CACHE_GLSL
#define VK264_PARITY_CACHE_GLSL

// Cache helpers shared by veryfast analysis, residual and entropy.  The
// analysis cache holds pre-final-qpel MVs; vfFinalValue reads the published
// selected-partition MVs without depending on shader shared-memory state.
shared ivec2 vfCacheMv[16];
shared int vfCacheRef[16];

int vfFloorDiv4(int v) { return v >= 0 ? v / 4 : -((-v + 3) / 4); }
int vfMod4(int v) { return v - 4 * vfFloorDiv4(v); }

void vfExternalValue(uint nmb, int rx, int ry, out ivec2 mv, out int ref) {
    mv = ivec2(0);
    if (isIntraMb(nmb)) { ref = -1; return; }
    uint base = MATCH_STRIDE * nmb;
    uint shape = (matches[base].mode >> 12u) & 3u;
    uint slot = 0u;
    if (shape == 1u) slot = 1u + uint((rx >> 1) + 2 * (ry >> 1));
    else if (shape == 2u) slot = 5u + uint(ry >> 1);
    else if (shape == 3u) slot = 7u + uint(rx >> 1);
    mv = matches[base + slot].mv;
    ref = int(partitionReferenceIndex(nmb, slot));
}

void vfCacheValue(uint mb, int nx, int ny, out ivec2 mv, out int ref) {
    // Only the first right-border entry (ny == -1) is initialized from
    // the top-right MB.  Later right-border entries remain unavailable;
    // x264_mb_predict_mv then falls back to the top-left cache entry.
    if (nx >= 4 && ny >= 0) { mv = ivec2(0); ref = -2; return; }
    int mbx = int(mb % pc.mbWidth), mby = int(mb / pc.mbWidth);
    int nmbx = mbx + vfFloorDiv4(nx), nmby = mby + vfFloorDiv4(ny);
    int rx = vfMod4(nx), ry = vfMod4(ny);
    mv = ivec2(0); ref = -2;
    if (nmbx < 0 || nmby < 0 || nmbx >= int(pc.mbWidth) || nmby >= int(pc.mbHeight)) return;
    uint nmb = uint(nmbx) + uint(nmby) * pc.mbWidth;
    if (nmb == paritySerialMb) {
        int index = ry * 4 + rx;
        mv = vfCacheMv[index]; ref = vfCacheRef[index];
    } else vfExternalValue(nmb, rx, ry, mv, ref);
}

void vfCacheSetRef(int x, int y, int width, int height, ivec2 mv, int ref) {
    for (int yy = y; yy < y + height; ++yy)
        for (int xx = x; xx < x + width; ++xx) {
            vfCacheMv[yy * 4 + xx] = mv;
            vfCacheRef[yy * 4 + xx] = ref;
        }
}

void vfCacheSet(int x, int y, int width, int height, ivec2 mv) {
    vfCacheSetRef(x, y, width, height, mv, 0);
}

void vfFinalValue(uint mb, int nx, int ny, out ivec2 mv, out int ref) {
    if (nx >= 4 && ny >= 0) { mv = ivec2(0); ref = -2; return; }
    int mbx = int(mb % pc.mbWidth), mby = int(mb / pc.mbWidth);
    int nmbx = mbx + vfFloorDiv4(nx), nmby = mby + vfFloorDiv4(ny);
    int rx = vfMod4(nx), ry = vfMod4(ny);
    mv = ivec2(0); ref = -2;
    if (nmbx < 0 || nmby < 0 || nmbx >= int(pc.mbWidth) || nmby >= int(pc.mbHeight)) return;
    uint nmb = uint(nmbx) + uint(nmby) * pc.mbWidth;
    if (nmb != mb) { vfExternalValue(nmb, rx, ry, mv, ref); return; }
    if (isIntraMb(mb)) { ref = -1; return; }
    uint base = MATCH_STRIDE * mb;
    uint shape = (matches[base].mode >> 12u) & 3u;
    uint slot = 0u;
    if (shape == 1u) slot = 1u + uint((rx >> 1) + 2 * (ry >> 1));
    else if (shape == 2u) slot = 5u + uint(ry >> 1);
    else if (shape == 3u) slot = 7u + uint(rx >> 1);
    mv = matches[base + slot].mv;
    ref = int(partitionReferenceIndex(nmb, slot));
}

void vfPredict(uint mb, int index, int width, int partitionKind, out ivec2 mvp) {
    const int sx[16] = int[16](0,1,0,1,2,3,2,3,0,1,0,1,2,3,2,3);
    const int sy[16] = int[16](0,0,1,1,0,0,1,1,2,2,3,3,2,2,3,3);
    int x = sx[index], y = sy[index];
    ivec2 a, b, c; int ra, rb, rc;
    vfCacheValue(mb, x - 1, y, a, ra);
    vfCacheValue(mb, x, y - 1, b, rb);
    vfCacheValue(mb, x + width, y - 1, c, rc);
    int ref = vfCacheRef[y * 4 + x];
    if ((index & 3) >= 2 + (width & 1) || rc == -2)
        vfCacheValue(mb, x - 1, y - 1, c, rc);
    if (partitionKind == 2) {
        if (index == 0 && rb == ref) { mvp = b; return; }
        if (index != 0 && ra == ref) { mvp = a; return; }
    } else if (partitionKind == 3) {
        if (index == 0 && ra == ref) { mvp = a; return; }
        if (index != 0 && rc == ref) { mvp = c; return; }
    }
    int count = int(ra == ref) + int(rb == ref) + int(rc == ref);
    if (count > 1) mvp = medianMv(a, b, c);
    else if (count == 1) mvp = ra == ref ? a : (rb == ref ? b : c);
    else if (rb == -2 && rc == -2 && ra != -2) mvp = a;
    else mvp = medianMv(a, b, c);
}

void vfPredictFinal(uint mb, int index, int width, int partitionKind, out ivec2 mvp) {
    const int sx[16] = int[16](0,1,0,1,2,3,2,3,0,1,0,1,2,3,2,3);
    const int sy[16] = int[16](0,0,1,1,0,0,1,1,2,2,3,3,2,2,3,3);
    int x = sx[index], y = sy[index];
    ivec2 a, b, c; int ra, rb, rc;
    vfFinalValue(mb, x - 1, y, a, ra);
    vfFinalValue(mb, x, y - 1, b, rb);
    vfFinalValue(mb, x + width, y - 1, c, rc);
    int ref = isIntraMb(mb) ? -1 : int(partitionPredictionReferenceIndex(mb, index, partitionKind));
    if ((index & 3) >= 2 + (width & 1) || rc == -2)
        vfFinalValue(mb, x - 1, y - 1, c, rc);
    if (partitionKind == 2) {
        if (index == 0 && rb == ref) { mvp = b; return; }
        if (index != 0 && ra == ref) { mvp = a; return; }
    } else if (partitionKind == 3) {
        if (index == 0 && ra == ref) { mvp = a; return; }
        if (index != 0 && rc == ref) { mvp = c; return; }
    }
    int count = int(ra == ref) + int(rb == ref) + int(rc == ref);
    if (count > 1) mvp = medianMv(a, b, c);
    else if (count == 1) mvp = ra == ref ? a : (rb == ref ? b : c);
    else if (rb == -2 && rc == -2 && ra != -2) mvp = a;
    else mvp = medianMv(a, b, c);
}

void vfPredict16Final(uint mb, out ivec2 mvp) { vfPredictFinal(mb, 0, 4, 0, mvp); }

// P_SKIP and the ref0 early probe always predict against reference zero,
// even when the current MB's selected partition uses a later reference.
void vfPredict16FinalRef0(uint mb, out ivec2 mvp) {
    ivec2 a, b, c;
    int ra, rb, rc;
    vfFinalValue(mb, -1, 0, a, ra);
    vfFinalValue(mb, 0, -1, b, rb);
    vfFinalValue(mb, 4, -1, c, rc);
    if (rc == -2) vfFinalValue(mb, -1, -1, c, rc);
    int count = int(ra == 0) + int(rb == 0) + int(rc == 0);
    if (count > 1) mvp = medianMv(a, b, c);
    else if (count == 1) mvp = ra == 0 ? a : (rb == 0 ? b : c);
    else if (rb == -2 && rc == -2 && ra != -2) mvp = a;
    else mvp = medianMv(a, b, c);
}

void vfPredictSkipFinal(uint mb, out ivec2 mvp) {
    ivec2 a, b;
    int ra, rb;
    vfFinalValue(mb, -1, 0, a, ra);
    vfFinalValue(mb, 0, -1, b, rb);
    if (ra == -2 || rb == -2 || (ra == 0 && all(equal(a, ivec2(0)))) ||
        (rb == 0 && all(equal(b, ivec2(0))))) {
        mvp = ivec2(0);
        return;
    }
    vfPredict16FinalRef0(mb, mvp);
}

#endif
