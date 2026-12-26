#ifndef VK264_DIRECT_MATH_GLSL
#define VK264_DIRECT_MATH_GLSL

// Progressive direct prediction over the per-picture history records in
// history.glsl.  This file is shared by the production stage and its small
// standalone history-fixture harness.

struct DirectNeighbor {
    int ref;
    ivec2 mv;
};

struct DirectResult {
    bool available;
    int partitionType;
    int refs[2][16];
    ivec2 mvs[2][16];
};

DirectNeighbor directNeighbor(int ref, ivec2 mv) {
    DirectNeighbor n;
    n.ref = ref;
    n.mv = mv;
    return n;
}

DirectResult directMakeResult(int partitionType) {
    DirectResult r;
    r.available = true;
    r.partitionType = partitionType;
    for (int list = 0; list < 2; ++list)
        for (int block = 0; block < 16; ++block) {
            r.refs[list][block] = 0;
            r.mvs[list][block] = ivec2(0);
        }
    return r;
}

bool directIsIntra(int type) { return type >= 0 && type <= 3; }
bool directValidPartition(int partitionType) { return partitionType >= 13 && partitionType <= 16; }

ivec2 directMedian(ivec2 a, ivec2 b, ivec2 c) {
    return min(max(a, b), max(min(a, b), c));
}

int directMinimumRef(DirectNeighbor a, DirectNeighbor b, DirectNeighbor c) {
    // x264 compares these as unsigned values, so negative intra/unavailable
    // markers lose to every nonnegative reference index.
    const uint value = min(uint(a.ref), min(uint(b.ref), uint(c.ref)));
    return value > 2147483647u ? -1 : int(value);
}

void directPredictNeighbor(DirectNeighbor a, DirectNeighbor b, DirectNeighbor c,
                           out int outRef, out ivec2 outMv) {
    const int ref = directMinimumRef(a, b, c);
    if (ref < 0) {
        outRef = -1;
        outMv = ivec2(0);
        return;
    }
    const int count = int(a.ref == ref) + int(b.ref == ref) + int(c.ref == ref);
    outRef = ref;
    if (count > 1) outMv = directMedian(a.mv, b.mv, c.mv);
    else if (a.ref == ref) outMv = a.mv;
    else if (b.ref == ref) outMv = b.mv;
    else if (c.ref == ref) outMv = c.mv;
    else if (b.ref == -2 && c.ref == -2 && a.ref != -2) outMv = a.mv;
    else outMv = directMedian(a.mv, b.mv, c.mv);
}

void directFill(inout DirectResult r, int list, int ref, ivec2 mv) {
    for (int block = 0; block < 16; ++block) {
        r.refs[list][block] = ref;
        r.mvs[list][block] = mv;
    }
}

int directRegionBlock(int x8, int y8, int x, int y) {
    return (2 * y8 + y) * 4 + 2 * x8 + x;
}

void directZeroRegion(inout DirectResult r, int list, int x8, int y8, int width, int height) {
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x)
            r.mvs[list][directRegionBlock(x8, y8, x, y)] = ivec2(0);
}

void directSetRegion(inout DirectResult r, int list, int x8, int y8,
                     int width, int height, int ref, ivec2 mv) {
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x) {
            const int block = directRegionBlock(x8, y8, x, y);
            r.refs[list][block] = ref;
            r.mvs[list][block] = mv;
        }
}

int directShift8(int value) {
    // Arithmetic >> 8 on x264's supported compilers, including negatives.
    return value >= 0 ? value / 256 : -((-value + 255) / 256);
}

DirectNeighbor directHistoryNeighbor(uint slot, uint mb, int list,
                                     int block, int quadrant) {
    return directNeighbor(historyRef(slot, mb, list, quadrant),
                          historyMv(slot, mb, list, block));
}

DirectResult directSpatial(uint mb) {
    const uint colSlot = bWords[5];
    const int colPartition = historyPartition(colSlot, mb);
    DirectResult r = directMakeResult(colPartition);
    if (!directValidPartition(colPartition)) {
        r.available = false;
        return r;
    }

    const uint x = mb % pc.mbWidth;
    const uint y = mb / pc.mbWidth;
    const bool hasLeft = x > 0u;
    const bool hasTop = y > 0u;
    const bool hasTopRight = hasTop && x + 1u < pc.mbWidth;
    const bool hasTopLeft = hasTop && hasLeft;
    const uint currentSlot = historySlot();

    int currentRef[2];
    ivec2 currentMv[2];
    for (int list = 0; list < 2; ++list) {
        DirectNeighbor a = hasLeft ? directHistoryNeighbor(currentSlot, mb - 1u, list, 3, 1)
                                   : directNeighbor(-2, ivec2(0));
        DirectNeighbor b = hasTop ? directHistoryNeighbor(currentSlot, mb - pc.mbWidth, list, 12, 2)
                                  : directNeighbor(-2, ivec2(0));
        DirectNeighbor c = hasTopRight ? directHistoryNeighbor(currentSlot, mb - pc.mbWidth + 1u, list, 12, 2)
                                       : directNeighbor(-2, ivec2(0));
        const DirectNeighbor d = hasTopLeft ? directHistoryNeighbor(currentSlot, mb - pc.mbWidth - 1u, list, 15, 3)
                                            : directNeighbor(-2, ivec2(0));
        if (c.ref == -2) c = d;
        directPredictNeighbor(a, b, c, currentRef[list], currentMv[list]);
        directFill(r, list, currentRef[list], currentMv[list]);
    }

    if (currentRef[0] < 0 && currentRef[1] < 0) {
        directFill(r, 0, 0, ivec2(0));
        directFill(r, 1, 0, ivec2(0));
        return r;
    }
    if ((all(equal(currentMv[0], ivec2(0))) && all(equal(currentMv[1], ivec2(0)))) ||
        directIsIntra(historyMbType(colSlot, mb)) ||
        (currentRef[0] != 0 && currentRef[1] != 0))
        return r;

    const int delta = 16 - r.partitionType;
    const int maxI8 = delta + 1;
    const int step = r.partitionType == 14 ? 2 : 1;
    const int width = 4 >> (delta & 1);
    const int height = 4 >> (delta >> 1);
    for (int i8 = 0; i8 < maxI8; i8 += step) {
        const int x8 = i8 & 1;
        const int y8 = i8 >> 1;
        const int o8 = x8 + 2 * y8;
        const int o4 = 3 * x8 + 12 * y8;
        int colList = -1;
        const int colRef0 = historyRef(colSlot, mb, 0, o8);
        if (colRef0 == 0) colList = 0;
        else if (colRef0 < 0 && historyRef(colSlot, mb, 1, o8) == 0) colList = 1;
        else continue;
        const ivec2 colMv = historyMv(colSlot, mb, colList, o4);
        if (abs(colMv.x) <= 1 && abs(colMv.y) <= 1) {
            if (currentRef[0] == 0) directZeroRegion(r, 0, x8, y8, width, height);
            if (currentRef[1] == 0) directZeroRegion(r, 1, x8, y8, width, height);
        }
    }
    return r;
}

DirectResult directTemporal(uint mb) {
    const uint colSlot = bWords[5];
    const int colPartition = historyPartition(colSlot, mb);
    DirectResult r = directMakeResult(colPartition);
    if (!directValidPartition(colPartition)) {
        r.available = false;
        return r;
    }
    for (int list = 0; list < 2; ++list)
        for (int block = 0; block < 16; ++block) r.refs[list][block] = 0;

    const int delta = 16 - r.partitionType;
    const int maxI8 = delta + 1;
    const int step = r.partitionType == 14 ? 2 : 1;
    const int width = 4 >> (delta & 1);
    const int height = 4 >> (delta >> 1);
    for (int i8 = 0; i8 < maxI8; i8 += step) {
        const int x8 = i8 & 1;
        const int y8 = i8 >> 1;
        const int o8 = x8 + 2 * y8;
        const int o4 = 3 * x8 + 12 * y8;
        if (directIsIntra(historyMbType(colSlot, mb))) {
            directSetRegion(r, 0, x8, y8, width, height, 0, ivec2(0));
            directSetRegion(r, 1, x8, y8, width, height, 0, ivec2(0));
            continue;
        }
        const int colRef = historyRef(colSlot, mb, 0, o8);
        if (colRef < -2 || colRef >= 16) {
            r.available = false;
            return r;
        }
        const int mapped = bColToList0(colRef);
        if (mapped < 0 || mapped >= 16) {
            r.available = false;
            return r;
        }
        const int scale = bTemporalScale(mapped);
        const ivec2 colMv = historyMv(colSlot, mb, 0, o4);
        const int mvY = colMv.y; // progressive yshift=1
        const ivec2 l0 = ivec2(directShift8(scale * colMv.x + 128),
                               directShift8(scale * mvY + 128));
        const ivec2 l1 = l0 - colMv;
        directSetRegion(r, 0, x8, y8, width, height, mapped, l0);
        directSetRegion(r, 1, x8, y8, width, height, 0, l1);
    }
    return r;
}

void directWriteResult(uint mb, DirectResult r) {
    const uint base = directBase(mb);
    historySetWord(base, uint(7) | (uint(r.partitionType) << 8u)); // B_DIRECT
    for (int list = 0; list < 2; ++list) {
        uint refWord = 0u;
        for (int quadrant = 0; quadrant < 4; ++quadrant) {
            // Top-left 4x4 block of each 8x8 quadrant: 0,2,8,10.
            const int block = (quadrant >> 1) * 8 + (quadrant & 1) * 2;
            const int ref = r.refs[list][block];
            refWord |= (uint(ref) & 255u) << (8u * uint(quadrant));
        }
        historySetWord(base + 1u + uint(list), refWord);
        for (int block = 0; block < 16; ++block)
            historySetWord(base + 3u + uint(list) * 16u + uint(block),
                           historyPackMv(r.mvs[list][block]));
    }
    historySetWord(base + 35u, r.available ? 1u : 0u);
}

#endif
