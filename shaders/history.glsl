#ifndef VK264_HISTORY_GLSL
#define VK264_HISTORY_GLSL

// Per-picture motion history appended to the existing Vectors/Motion SSBO.
// Each MB occupies 36 32-bit words: type/partition, two packed ref8 words,
// 32 packed MV pairs (L0 then L1), and one reserved word.  The enclosing
// MotionMatch array is four words, so historyBase is always entry-aligned.
const uint HISTORY_STRIDE = 36u;

bool historyEnabled() { return bWords[8] != 0u; }
uint historySlot() { return bWords[7]; }

uint historyBase(uint slot, uint mb) {
    const uint mbCount = pc.mbWidth * pc.mbHeight;
    const uint vectorEntries = (10u + pc.references) * mbCount;
    // historyGetWord indexes 32-bit words; the existing vector prefix is
    // counted in MotionMatch entries (four words each).
    return 4u * vectorEntries + (slot * mbCount + mb) * HISTORY_STRIDE;
}

uint directBase(uint mb) {
    const uint mbCount = pc.mbWidth * pc.mbHeight;
    const uint vectorEntries = (10u + pc.references) * mbCount;
    const uint historyWords = (pc.references + 2u) * mbCount * HISTORY_STRIDE;
    return 4u * vectorEntries + historyWords + mb * HISTORY_STRIDE;
}

uint historyGetWord(uint index) {
    const uint entry = index >> 2u;
    const uint part = index & 3u;
    if (part == 0u) return uint(matches[entry].mv.x);
    if (part == 1u) return uint(matches[entry].mv.y);
    if (part == 2u) return matches[entry].cost;
    return matches[entry].mode;
}

void historySetWord(uint index, uint value) {
    const uint entry = index >> 2u;
    const uint part = index & 3u;
    if (part == 0u) matches[entry].mv.x = int(value);
    else if (part == 1u) matches[entry].mv.y = int(value);
    else if (part == 2u) matches[entry].cost = value;
    else matches[entry].mode = value;
}

uint historyPackMv(ivec2 mv) {
    return (uint(mv.x) & 65535u) | ((uint(mv.y) & 65535u) << 16u);
}

ivec2 historyUnpackMv(uint value) {
    const int x = int(value & 65535u);
    const int y = int((value >> 16u) & 65535u);
    return ivec2(x >= 32768 ? x - 65536 : x, y >= 32768 ? y - 65536 : y);
}

int historyMbType(uint slot, uint mb) {
    return int(historyGetWord(historyBase(slot, mb)) & 255u);
}

int historyPartition(uint slot, uint mb) {
    return int((historyGetWord(historyBase(slot, mb)) >> 8u) & 255u);
}

int historyRef(uint slot, uint mb, int list, int quadrant) {
    const uint packed = historyGetWord(historyBase(slot, mb) + 1u + uint(list));
    const int value = int((packed >> (8u * uint(quadrant))) & 255u);
    return value >= 128 ? value - 256 : value;
}

ivec2 historyMv(uint slot, uint mb, int list, int block) {
    const uint index = historyBase(slot, mb) + 3u + uint(list) * 16u + uint(block);
    return historyUnpackMv(historyGetWord(index));
}

// Direct records use the same packed representation but live at directBase,
// not in a picture-history slot.  Refs are quadrant values; MVs are stored per
// 4x4 block and are uniform within each 8x8 quadrant after x264 expansion.
bool directRecordAvailable(uint mb) {
    return historyGetWord(directBase(mb) + 35u) != 0u;
}
int directRecordPartition(uint mb) {
    return int((historyGetWord(directBase(mb)) >> 8u) & 255u);
}
int directRecordRef(uint mb, int list, int quadrant) {
    const uint packed = historyGetWord(directBase(mb) + 1u + uint(list));
    const int value = int((packed >> (8u * uint(quadrant))) & 255u);
    return value >= 128 ? value - 256 : value;
}
ivec2 directRecordMv(uint mb, int list, int block) {
    const uint index = directBase(mb) + 3u + uint(list) * 16u + uint(block);
    return historyUnpackMv(historyGetWord(index));
}
int directQuadrantBlock(int quadrant) {
    return (quadrant >> 1) * 8 + (quadrant & 1) * 2;
}
ivec2 directRecordQuadrantMv(uint mb, int list, int quadrant) {
    return directRecordMv(mb, list, directQuadrantBlock(quadrant));
}

#ifndef VK264_HISTORY_READ_ONLY
// Write the final cache representation used by x264_macroblock_cache_save.
// P/I, the current B_L0 milestone, and direct records are representable now.
// B L1/BI history remains a separate implementation task.  The caller invokes
// this once per MB after residual finalization.
void writeMotionHistory(uint mb) {
    if (!historyEnabled()) return;
    const uint slot = historySlot();
    const uint base = historyBase(slot, mb);
    const uint matchBase = MATCH_STRIDE * mb;
    const bool intra = isIntraMb(mb);
    const uint shape = intra ? 0u : partitionShape(mb);
    int type = 2; // I_16x16
    if (intra) type = isI4x4Mb(mb) ? 0 : 2; // I_4x4 / I_16x16
    else if (bFrame()) {
        if (bIsSkip(mb)) type = 18;       // B_SKIP
        else if (bIsDirect(mb)) type = 7; // B_DIRECT
        else type = 8;                   // current B_L0_L0 milestone
    } else if ((matches[matchBase].mode & 0x80000000u) != 0u || bIsSkip(mb)) {
        type = 6; // P_SKIP
    } else if (shape == 1u) {
        type = 5; // P_8x8
    } else {
        type = 4; // P_L0
    }
    const bool directHistory = bFrame() && type == 7 && directRecordAvailable(mb);
    const int partitionType = directHistory ? directRecordPartition(mb) :
                              intra || shape == 0u ? 16 :
                              shape == 1u ? 13 : shape == 2u ? 14 : 15;
    historySetWord(base, uint(type) | (uint(partitionType) << 8u));

    uint refWords[2] = {0u, 0u};
    for (int list = 0; list < 2; ++list) {
        for (int quadrant = 0; quadrant < 4; ++quadrant) {
            int ref = -1;
            if (directHistory) {
                ref = directRecordRef(mb, list, quadrant);
            } else if (!intra && (!bFrame() || type == 8)) {
                const int bx = (quadrant & 1) * 2;
                const int by = (quadrant >> 1) * 2;
                const uint part = partitionSlot(shape, 0, bx, by);
                ref = list == 0 ? int(partitionReferenceIndex(mb, part)) : -1;
            }
            refWords[list] |= (uint(ref) & 255u) << (8u * uint(quadrant));
        }
        historySetWord(base + 1u + uint(list), refWords[list]);
    }

    for (int list = 0; list < 2; ++list) {
        for (int block = 0; block < 16; ++block) {
            ivec2 mv = ivec2(0);
            if (directHistory) {
                mv = directRecordMv(mb, list, block);
            } else if (!intra && (!bFrame() || type == 8)) {
                const int bx = block & 3;
                const int by = block >> 2;
                const uint part = partitionSlot(shape, 0, bx, by);
                if (list == 0) mv = matches[matchBase + part].mv;
            }
            historySetWord(base + 3u + uint(list) * 16u + uint(block), historyPackMv(mv));
        }
    }
    historySetWord(base + 35u, 0u);
}
#endif

#endif
